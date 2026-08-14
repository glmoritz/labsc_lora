/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * LR-FHSS transmit example for the Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262).
 *
 * Sends one LR-FHSS frame every LR_FHSS_TX_PERIOD_S seconds and reports what
 * the radio did with it. Nothing here is LoRaWAN: no join, no keys, no MAC
 * header. It is a raw physical-layer frame, which is what you want when the
 * question is "does LR-FHSS work on this board".
 *
 * The physical parameters below are still borrowed from the LoRaWAN regional
 * profiles, for one practical reason: an off-the-shelf LR-FHSS gateway will
 * only demodulate what its region expects. Deviate from the preset and you
 * transmit something no receiver you own can decode.
 *
 * Remember the radio can send LR-FHSS but cannot receive it — see lr_fhss_tx.h.
 */

#include "lr_fhss_tx.h"

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/random/random.h>

#include <stdio.h>
#include <string.h>

LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

/*
 * ---------------------------------------------------------------------------
 * Regional profile
 * ---------------------------------------------------------------------------
 * Pick one. AU915 is the default: it is the LoRaWAN region used in Brazil, and
 * the 915-928 MHz half of its plan is the one Anatel opens for this class of
 * device.
 *
 * The grid is not a free choice — it is a property of the region, and the
 * hop sequence generator produces frequencies that only land on legal
 * channels if it matches. Likewise header_count follows the coding rate:
 * 3 blocks for CR 1/3, 2 for CR 2/3.
 */
#define REGION_EU868 1
#define REGION_US915 2
#define REGION_AU915 3

#ifndef LR_FHSS_REGION
#define LR_FHSS_REGION REGION_AU915
#endif

/*
 * LoRaWAN's LR-FHSS sync word, identical across EU868, US915 and AU915.
 * From lora-basics-modem, region_*_defs.h.
 */
static const uint8_t lr_fhss_sync_word[LR_FHSS_TX_SYNC_WORD_LEN] = {0x2C, 0x0F, 0x79, 0x95};

#if LR_FHSS_REGION == REGION_EU868
/* LoRaWAN EU868 DR8: CR 1/3 over a 137 kHz channel, 3906 Hz grid. */
static const struct lr_fhss_tx_params tx_params = {
	.center_freq_hz = 868300000U,
	.tx_power_dbm = 14, /* EU868 ERP ceiling */
	.cr = LR_FHSS_V1_CR_1_3,
	.bw = LR_FHSS_V1_BW_136719_HZ,
	.grid = LR_FHSS_V1_GRID_3906_HZ,
	.header_count = 3U,
	.device_offset = 0, /* range [-4, 3] on this grid */
	.enable_hopping = true,
	.sync_word = lr_fhss_sync_word,
};
#elif LR_FHSS_REGION == REGION_US915
/* LoRaWAN US915: CR 1/3 over a 1.523 MHz channel, 25391 Hz grid. */
static const struct lr_fhss_tx_params tx_params = {
	.center_freq_hz = 904600000U,
	.tx_power_dbm = 14,
	.cr = LR_FHSS_V1_CR_1_3,
	.bw = LR_FHSS_V1_BW_1523438_HZ,
	.grid = LR_FHSS_V1_GRID_25391_HZ,
	.header_count = 3U,
	.device_offset = 0, /* range [-26, 25] on this grid */
	.enable_hopping = true,
	.sync_word = lr_fhss_sync_word,
};
#elif LR_FHSS_REGION == REGION_AU915
/*
 * LoRaWAN AU915 DR7: CR 1/3 over a 1.523 MHz channel, 25391 Hz grid.
 * 916.6 MHz puts the occupied width at 915.84-917.36 MHz, inside the
 * 915-928 MHz sub-band.
 */
static const struct lr_fhss_tx_params tx_params = {
	.center_freq_hz = 916600000U,
	.tx_power_dbm = 14,
	.cr = LR_FHSS_V1_CR_1_3,
	.bw = LR_FHSS_V1_BW_1523438_HZ,
	.grid = LR_FHSS_V1_GRID_25391_HZ,
	.header_count = 3U,
	.device_offset = 0, /* range [-26, 25] on this grid */
	.enable_hopping = true,
	.sync_word = lr_fhss_sync_word,
};
#else
#error "LR_FHSS_REGION must be one of REGION_EU868, REGION_US915, REGION_AU915"
#endif

/* Seconds between frames. LR-FHSS is slow; leave room for the duty cycle. */
#define LR_FHSS_TX_PERIOD_S 10U

/* Generous relative to the computed time on air, which is logged at boot. */
#define LR_FHSS_TX_TIMEOUT_MS 10000U

static const struct device *const radio = DEVICE_DT_GET(DT_ALIAS(lora0));

static uint8_t payload[32];
static unsigned int hop_sequence_count;

/* Build a payload that identifies the frame on the receiving end. */
static uint16_t build_payload(uint32_t counter)
{
	int n = snprintf((char *)payload, sizeof(payload), "LR-FHSS #%u", counter);

	if (n < 0) {
		return 0U;
	}
	if ((size_t)n > sizeof(payload)) {
		n = sizeof(payload);
	}

	return (uint16_t)n;
}

static int report_configuration(void)
{
	uint32_t toa_ms = 0U;
	int ret;

	ret = lr_fhss_tx_hop_sequence_count(&hop_sequence_count);
	if (ret != 0) {
		LOG_ERR("could not read hop sequence count (%d)", ret);
		return ret;
	}

	ret = lr_fhss_tx_time_on_air_ms((uint16_t)sizeof(payload), &toa_ms);
	if (ret != 0) {
		LOG_ERR("could not compute time on air (%d)", ret);
		return ret;
	}

	LOG_INF("centre %u Hz, %d dBm, %u hop sequences", tx_params.center_freq_hz,
		tx_params.tx_power_dbm, hop_sequence_count);
	LOG_INF("time on air for a %u byte payload: %u ms", (unsigned int)sizeof(payload),
		toa_ms);

	if (hop_sequence_count == 0U) {
		LOG_ERR("no hop sequences available — parameters are inconsistent");
		return -EINVAL;
	}

	return 0;
}

int main(void)
{
	uint32_t counter = 0U;
	int ret;

	LOG_INF("LR-FHSS transmit example");

	if (!device_is_ready(radio)) {
		LOG_ERR("radio %s not ready", radio->name);
		return -ENODEV;
	}

	ret = lr_fhss_tx_init(radio, &tx_params);
	if (ret != 0) {
		LOG_ERR("LR-FHSS init failed (%d)", ret);
		return ret;
	}

	if (report_configuration() != 0) {
		return -EINVAL;
	}

	for (;;) {
		uint16_t hop_id = (uint16_t)(sys_rand32_get() % hop_sequence_count);
		uint16_t len = build_payload(counter);
		int64_t started = k_uptime_get();

		ret = lr_fhss_tx_send(payload, len, hop_id, K_MSEC(LR_FHSS_TX_TIMEOUT_MS));
		if (ret == 0) {
			LOG_INF("frame %u sent: %u bytes, hop seq %u, %u hops, %lld ms",
				counter, len, hop_id, lr_fhss_tx_last_hop_count(),
				k_uptime_get() - started);
		} else {
			LOG_ERR("frame %u failed (%d)", counter, ret);
		}

		counter++;
		k_sleep(K_SECONDS(LR_FHSS_TX_PERIOD_S));
	}

	return 0;
}
