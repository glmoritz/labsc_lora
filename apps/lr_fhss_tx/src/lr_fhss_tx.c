/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * LR-FHSS transmitter — see lr_fhss_tx.h for what this is and why the Zephyr
 * LoRa API cannot do it.
 *
 * The transmit sequence below mirrors LoRa Basics Modem's own, in
 * lr1_stack_mac_layer.c (lr1_stack_mac_tx_lr_fhss_launch_callback_for_rp) and
 * radio_planner.c. Deliberately: LR-FHSS has ordering requirements that are
 * not obvious from the API, and the stack that ships with the radio driver is
 * the authority on them.
 */

#include "lr_fhss_tx.h"

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <string.h>

/*
 * Private header of Zephyr's LoRa Basics Modem driver
 * (drivers/lora/lora-basics-modem/lbm_common.h). Its CMakeLists does
 * zephyr_include_directories(.), so it is reachable from an application.
 *
 * Two things are needed from it:
 *
 *   - struct lbm_lora_config_common, documented as "must be first element of
 *     device config". That contract is what lets us recover the radio
 *     abstraction handle from the device: dev->config *starts with* this
 *     struct, whatever the per-radio config wraps around it.
 *   - lbm_driver_add_dio1_gpio_callback(), the driver's hook for a second
 *     consumer of the DIO1 interrupt line. Zephyr's own LBM modem HAL uses
 *     the same hook, so this is a supported entry point, not a back door.
 *
 * Note: this header has no include guard. Include it exactly once.
 */
#include "lbm_common.h"

/* Semtech radio abstraction layer, from the lora-basics-modem module. */
#include "ral.h"

LOG_MODULE_REGISTER(lr_fhss_tx, CONFIG_LR_FHSS_TX_LOG_LEVEL);

/*
 * ---------------------------------------------------------------------------
 * Interrupt ownership
 * ---------------------------------------------------------------------------
 * The SX126x driver installs its own DIO1 callback at init, which schedules a
 * work item that reads the interrupt status and clears every bit. If that ran
 * during one of our frames it would consume the hop interrupt and the
 * transmission would stall on a frequency it should have left.
 *
 * It does not run, because that work item switches on the driver's modem_mode
 * and MODE_SLEEP — the value it holds until the Zephyr LoRa API is used —
 * returns immediately, before touching the radio. So the rule this module
 * depends on is:
 *
 *   DO NOT call lora_send(), lora_recv() or lora_config() on the same device.
 *
 * Mixing the two APIs on one radio will corrupt both. The cost of coexistence
 * is one "Unexpected modem mode (0)" warning per interrupt from the driver;
 * prj.conf turns the LoRa driver's log level down to errors to keep the
 * console readable.
 */

static const struct device *s_dev;
static const ral_t *s_ral;

static ral_lr_fhss_params_t s_params;
static uint8_t s_sync_word[LR_FHSS_TX_SYNC_WORD_LEN];
static int8_t s_tx_power_dbm;

/*
 * Scratch space for the radio driver's LR-FHSS state machine. The RAL contract
 * (ral_defs.h) is that RAL_LR_FHSS_STATE_MAXSIZE bytes is enough for any
 * supported transceiver. Aligned because the SX126x layout holds 32-bit
 * fields.
 */
static uint8_t s_fhss_state[RAL_LR_FHSS_STATE_MAXSIZE] __aligned(4);

static struct gpio_callback s_dio1_cb;
static K_SEM_DEFINE(s_dio1_sem, 0, 1);
static struct k_mutex s_tx_lock;

static uint32_t s_last_hop_count;

static void dio1_isr(const struct device *port, struct gpio_callback *cb, uint32_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	/*
	 * Interrupt context: no SPI here. Reading the radio's interrupt status
	 * is a bus transaction that can block, so it happens in the thread
	 * inside lr_fhss_tx_send().
	 */
	k_sem_give(&s_dio1_sem);
}

int lr_fhss_tx_init(const struct device *dev, const struct lr_fhss_tx_params *params)
{
	const struct lbm_lora_config_common *cfg;

	if ((dev == NULL) || (params == NULL) || (params->sync_word == NULL)) {
		return -EINVAL;
	}

	if (!device_is_ready(dev)) {
		LOG_ERR("radio %s not ready", dev->name);
		return -ENODEV;
	}

	if ((params->header_count == 0U) || (params->center_freq_hz == 0U)) {
		return -EINVAL;
	}

	/* See the note above: the common config is the head of dev->config. */
	cfg = dev->config;
	s_dev = dev;
	s_ral = &cfg->ralf.ral;

	memcpy(s_sync_word, params->sync_word, sizeof(s_sync_word));
	s_tx_power_dbm = params->tx_power_dbm;

	s_params.lr_fhss_params.sync_word = s_sync_word;
	s_params.lr_fhss_params.modulation_type = LR_FHSS_V1_MODULATION_TYPE_GMSK_488;
	s_params.lr_fhss_params.cr = params->cr;
	s_params.lr_fhss_params.grid = params->grid;
	s_params.lr_fhss_params.bw = params->bw;
	s_params.lr_fhss_params.enable_hopping = params->enable_hopping;
	s_params.lr_fhss_params.header_count = params->header_count;
	s_params.center_frequency_in_hz = params->center_freq_hz;
	s_params.device_offset = params->device_offset;

	k_mutex_init(&s_tx_lock);

	return lbm_driver_add_dio1_gpio_callback(dev, &s_dio1_cb, dio1_isr);
}

int lr_fhss_tx_hop_sequence_count(unsigned int *count)
{
	if (s_ral == NULL) {
		return -ENODEV;
	}
	if (count == NULL) {
		return -EINVAL;
	}

	if (ral_lr_fhss_get_hop_sequence_count(s_ral, &s_params, count) != RAL_STATUS_OK) {
		return -EIO;
	}

	return 0;
}

int lr_fhss_tx_time_on_air_ms(uint16_t payload_len, uint32_t *toa_ms)
{
	if (s_ral == NULL) {
		return -ENODEV;
	}
	if (toa_ms == NULL) {
		return -EINVAL;
	}

	if (ral_lr_fhss_get_time_on_air_in_ms(s_ral, &s_params, payload_len, toa_ms) !=
	    RAL_STATUS_OK) {
		return -EIO;
	}

	return 0;
}

uint32_t lr_fhss_tx_last_hop_count(void)
{
	return s_last_hop_count;
}

/* Load the frame and start the PA. Radio-touching half of a transmission. */
static int tx_start(const uint8_t *payload, uint16_t len, uint16_t hop_sequence_id)
{
	ral_status_t status;

	/*
	 * The driver parks the radio in warm-start sleep after its own init,
	 * so the first bus access wakes it. Re-assert standby explicitly
	 * rather than assume which state we were left in.
	 */
	status = ral_set_standby(s_ral, RAL_STANDBY_CFG_RC);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("standby failed (%d)", status);
		return -EIO;
	}

	/* Packet type + modulation. Must precede the PA and frame setup. */
	status = ral_lr_fhss_init(s_ral, &s_params);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("LR-FHSS init failed (%d)", status);
		return -EIO;
	}

	status = ral_set_tx_cfg(s_ral, s_tx_power_dbm, s_params.center_frequency_in_hz);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("PA config failed (%d)", status);
		return -EIO;
	}

	/*
	 * HOP is as essential as TX_DONE here: the radio stops at each hop
	 * boundary and waits to be told the next frequency. Miss the interrupt
	 * and the frame dies mid-flight.
	 */
	status = ral_set_dio_irq_params(s_ral, RAL_IRQ_TX_DONE | RAL_IRQ_LR_FHSS_HOP);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("IRQ config failed (%d)", status);
		return -EIO;
	}

	status = ral_clear_irq_status(s_ral, RAL_IRQ_ALL);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("IRQ clear failed (%d)", status);
		return -EIO;
	}

	/*
	 * Builds the physical frame — header blocks, FEC, interleaving — picks
	 * the hop sequence, and writes both the payload and the head of the
	 * frequency table into the chip. This is also where the parameters are
	 * validated, so a bad CR/BW/grid/length combination is rejected here
	 * rather than radiated.
	 */
	status = ral_lr_fhss_build_frame(s_ral, &s_params,
					 (ral_lr_fhss_memory_state_t)s_fhss_state,
					 hop_sequence_id, payload, len);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("frame build failed (%d) — check payload length and parameters",
			status);
		return -EINVAL;
	}

	/*
	 * No antenna switching to do: the board wires the RF switch to DIO2
	 * and the devicetree sets dio2-tx-enable, so the radio drives it.
	 */
	status = ral_set_tx(s_ral);
	if (status != RAL_STATUS_OK) {
		LOG_ERR("TX start failed (%d)", status);
		return -EIO;
	}

	return 0;
}

/* Service hops until the frame completes. Returns 0, -EIO or -ETIMEDOUT. */
static int tx_wait(k_timeout_t timeout, uint32_t *hops)
{
	k_timepoint_t deadline = sys_timepoint_calc(timeout);

	*hops = 0U;

	for (;;) {
		ral_irq_t irq;

		if (k_sem_take(&s_dio1_sem, sys_timepoint_timeout(deadline)) != 0) {
			LOG_ERR("timed out after %u hops — no TX done", *hops);
			return -ETIMEDOUT;
		}

		if (ral_get_and_clear_irq_status(s_ral, &irq) != RAL_STATUS_OK) {
			LOG_ERR("IRQ read failed");
			return -EIO;
		}

		/*
		 * Both bits can be set in one read. Hop first: it is the
		 * earlier event, and handling it after TX done would program a
		 * frequency for a frame that has already ended.
		 */
		if (irq & RAL_IRQ_LR_FHSS_HOP) {
			if (ral_lr_fhss_handle_hop(s_ral, &s_params,
						   (ral_lr_fhss_memory_state_t)s_fhss_state) !=
			    RAL_STATUS_OK) {
				LOG_ERR("hop %u failed", *hops);
				return -EIO;
			}
			(*hops)++;
		}

		if (irq & RAL_IRQ_TX_DONE) {
			if (ral_lr_fhss_handle_tx_done(
				    s_ral, &s_params,
				    (ral_lr_fhss_memory_state_t)s_fhss_state) != RAL_STATUS_OK) {
				LOG_WRN("TX done cleanup failed");
			}
			return 0;
		}
	}
}

int lr_fhss_tx_send(const uint8_t *payload, uint16_t len, uint16_t hop_sequence_id,
		    k_timeout_t timeout)
{
	uint32_t hops = 0U;
	int ret;

	if (s_ral == NULL) {
		return -ENODEV;
	}
	if ((payload == NULL) || (len == 0U)) {
		return -EINVAL;
	}

	k_mutex_lock(&s_tx_lock, K_FOREVER);

	/* Drop any interrupt left over from a previous frame. */
	k_sem_reset(&s_dio1_sem);

	ret = tx_start(payload, len, hop_sequence_id);
	if (ret == 0) {
		ret = tx_wait(timeout, &hops);
		s_last_hop_count = hops;
	}

	/*
	 * Always return the radio to sleep, including after a failure — a PA
	 * left keyed by an aborted frame is both a power drain and an
	 * unintended emission. Warm start, so the configuration survives.
	 */
	(void)ral_set_sleep(s_ral, true);

	k_mutex_unlock(&s_tx_lock);

	return ret;
}
