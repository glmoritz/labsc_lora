/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * LoRaWAN over LR-FHSS — Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262), AU915,
 * against ChirpStack. Built on Semtech's USP / LoRa Basics Modem stack.
 *
 * WHY THIS IS THE INTERESTING ONE
 * -------------------------------
 * In AU915, LBM maps the LR-FHSS datarate to the LR_FHSS modulation
 * (region_au_915.c), so pinning the uplink datarate here does not produce a
 * raw frame that nothing can decode — it produces a REAL LoRaWAN uplink,
 * carried by LR-FHSS, with a MAC header a gateway will demodulate and hand to
 * the network server. That is the difference between transmitting LR-FHSS and
 * being able to prove you transmitted it.
 *
 * STRUCTURE
 * ---------
 * LBM is an event-driven engine, not a blocking API. main() runs the engine
 * loop; everything else happens in modem_event_callback() as events arrive.
 * Do not add blocking work to either — the engine's return value is how long
 * it may sleep before it must run again, and overrunning it costs RX windows.
 */

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/lorawan_lbm/lorawan_hal_init.h>

#include <smtc_modem_api.h>
#include <smtc_modem_hal.h>
#include <smtc_modem_utilities.h>
#include <smtc_sw_platform_helper.h>
#include <smtc_zephyr_usp_api.h>

#include <string.h>

/*
 * The `usp` log module is DECLARED by the USP subsystem (zephyr_usp_thread.c,
 * zephyr_usp_initialization.c) but registered nowhere inside it — the
 * application owns it. Without this line the build fails at link time with an
 * undefined reference to `log_dynamic_usp`, which does not obviously point
 * back here.
 */
LOG_MODULE_REGISTER(usp, CONFIG_USP_LOG_LEVEL);

#define STACK_ID 0

/* Credentials and region come from devicetree — see the board overlay. */
static const uint8_t user_dev_eui[8] = DT_PROP(DT_PATH(zephyr_user), user_lorawan_device_eui);
static const uint8_t user_join_eui[8] = DT_PROP(DT_PATH(zephyr_user), user_lorawan_join_eui);
static const uint8_t user_gen_app_key[16] = DT_PROP(DT_PATH(zephyr_user), user_lorawan_gen_app_key);
static const uint8_t user_app_key[16] = DT_PROP(DT_PATH(zephyr_user), user_lorawan_app_key);

#define DT_MODEM_REGION(region) DT_CAT(SMTC_MODEM_REGION_, region)
#define MODEM_REGION                                                                               \
	DT_MODEM_REGION(DT_STRING_UNQUOTED(DT_PATH(zephyr_user), user_lorawan_region))

static const struct device *const transceiver =
	DEVICE_DT_GET(DT_CHOSEN(zephyr_lorawan_transceiver));

/*
 * AU915 uplink datarates: DR0-DR6 are LoRa, DR7 is LR-FHSS (CR 1/3 over a
 * 1.523 MHz channel). Forcing the custom ADR distribution to all-DR7 is what
 * makes every uplink an LR-FHSS uplink.
 *
 * Set LRFHSS_FORCE to 0 to fall back to network-controlled ADR — useful to
 * prove the link works at all before blaming the modulation.
 */
#define LRFHSS_FORCE       1
#define AU915_DR_LR_FHSS   7
#define UPLINK_PERIOD_S    60U
#define UPLINK_FPORT       2U

static const uint8_t adr_all_lr_fhss[SMTC_MODEM_CUSTOM_ADR_DATA_LENGTH] = {
	AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS,
	AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS,
	AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS,
	AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS, AU915_DR_LR_FHSS,
};

static uint32_t uplink_counter;

static void log_return_code(const char *what, smtc_modem_return_code_t rc)
{
	if (rc != SMTC_MODEM_RC_OK) {
		LOG_ERR("%s failed: rc=%d", what, (int)rc);
	}
}

static void send_uplink(void)
{
	uint8_t payload[4];

	payload[0] = (uint8_t)(uplink_counter >> 24);
	payload[1] = (uint8_t)(uplink_counter >> 16);
	payload[2] = (uint8_t)(uplink_counter >> 8);
	payload[3] = (uint8_t)uplink_counter;

	log_return_code("request_uplink",
			smtc_modem_request_uplink(STACK_ID, UPLINK_FPORT, false, payload,
						  sizeof(payload)));

	LOG_INF("uplink %u queued (%s)", uplink_counter,
		LRFHSS_FORCE ? "DR7 / LR-FHSS" : "network-controlled DR");
	uplink_counter++;
}

static void handle_reset(void)
{
	LOG_INF("modem reset — configuring");

	log_return_code("set_deveui", smtc_modem_set_deveui(STACK_ID, user_dev_eui));
	log_return_code("set_joineui", smtc_modem_set_joineui(STACK_ID, user_join_eui));
	log_return_code("set_appkey", smtc_modem_set_appkey(STACK_ID, user_gen_app_key));
	log_return_code("set_nwkkey", smtc_modem_set_nwkkey(STACK_ID, user_app_key));
	log_return_code("set_region", smtc_modem_set_region(STACK_ID, MODEM_REGION));

	LOG_INF("DevEUI %02X%02X%02X%02X%02X%02X%02X%02X", user_dev_eui[0], user_dev_eui[1],
		user_dev_eui[2], user_dev_eui[3], user_dev_eui[4], user_dev_eui[5],
		user_dev_eui[6], user_dev_eui[7]);

	/*
	 * NOTE ON SUB-BANDS. LBM deliberately offers no API to pin an AU915
	 * sub-band before joining: it follows the specification and scans the
	 * whole plan during the join, then narrows to whatever ChMask the
	 * network sends in the join accept. So a sub-band 3 gateway still works
	 * — the device finds it — but the join takes longer than with a stack
	 * that lets you pin the mask up front. See README.md.
	 */

	LOG_INF("joining AU915 over OTAA");
	log_return_code("join_network", smtc_modem_join_network(STACK_ID));
}

static void handle_joined(void)
{
	LOG_INF("JOINED");

#if LRFHSS_FORCE
	/*
	 * Only meaningful once joined — the call fails with RC_FAIL before
	 * that. Custom ADR overrides the network's datarate choice, which is
	 * the point: we want LR-FHSS whether or not the server would pick it.
	 */
	log_return_code("adr_set_profile",
			smtc_modem_adr_set_profile(STACK_ID, SMTC_MODEM_ADR_PROFILE_CUSTOM,
						   adr_all_lr_fhss));
	LOG_INF("ADR pinned to DR%d — uplinks will be LR-FHSS", AU915_DR_LR_FHSS);
#endif

	send_uplink();
	log_return_code("alarm_start_timer", smtc_modem_alarm_start_timer(UPLINK_PERIOD_S));
}

static void modem_event_callback(void)
{
	smtc_modem_event_t event = {0};
	uint8_t pending = 0;

	do {
		if (smtc_modem_get_event(&event, &pending) != SMTC_MODEM_RC_OK) {
			return;
		}

		switch (event.event_type) {
		case SMTC_MODEM_EVENT_RESET:
			handle_reset();
			break;

		case SMTC_MODEM_EVENT_JOINED:
			handle_joined();
			break;

		case SMTC_MODEM_EVENT_JOINFAIL:
			/*
			 * Not fatal and not a reason to intervene: LBM retries
			 * on its own schedule, backing off as the spec requires.
			 */
			LOG_WRN("join failed — LBM will retry");
			break;

		case SMTC_MODEM_EVENT_ALARM:
			send_uplink();
			log_return_code("alarm_start_timer",
					smtc_modem_alarm_start_timer(UPLINK_PERIOD_S));
			break;

		case SMTC_MODEM_EVENT_TXDONE:
			LOG_INF("TX done");
			break;

		case SMTC_MODEM_EVENT_DOWNDATA: {
			uint8_t rx_payload[242];
			uint8_t rx_size = 0;
			smtc_modem_dl_metadata_t meta = {0};
			uint8_t remaining = 0;

			if (smtc_modem_get_downlink_data(rx_payload, &rx_size, &meta, &remaining) ==
			    SMTC_MODEM_RC_OK) {
				LOG_INF("downlink: port %u, %u bytes, RSSI %d dBm, SNR %d dB",
					meta.fport, rx_size, meta.rssi - 64, meta.snr / 4);
				if (rx_size > 0U) {
					LOG_HEXDUMP_INF(rx_payload, rx_size, "downlink payload");
				}
			}
			break;
		}

		default:
			LOG_INF("modem event %u", (unsigned int)event.event_type);
			break;
		}
	} while (pending > 0U);
}

int main(void)
{
	LOG_INF("=== LoRaWAN over LR-FHSS — AU915 (USP / LoRa Basics Modem) ===");

	if (!device_is_ready(transceiver)) {
		LOG_ERR("transceiver %s not ready", transceiver->name);
		return -ENODEV;
	}
	LOG_INF("transceiver %s ready", transceiver->name);

	/*
	 * Init order is fixed: platform helper, then the radio scheduler, then
	 * the modem. smtc_modem_init() must come after smtc_rac_init().
	 *
	 * Note what is NOT here. With CONFIG_USP_MAIN_THREAD=y the USP thread
	 * calls lorawan_smtc_modem_hal_init() itself and runs the engine loop;
	 * doing either from the application would init the HAL twice and drive
	 * the engine from two threads.
	 */
	SMTC_SW_PLATFORM_INIT();
	SMTC_SW_PLATFORM_VOID(smtc_rac_init());
	SMTC_SW_PLATFORM_VOID(smtc_modem_init(&modem_event_callback));

	LOG_INF("modem started — the stack drives itself from here");

	/*
	 * Everything real happens in modem_event_callback(), on the USP thread.
	 * main() has no further role.
	 */
	for (;;) {
		k_sleep(K_FOREVER);
	}

	return 0;
}
