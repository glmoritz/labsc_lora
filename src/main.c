/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * LoRaWAN OTAA join on AU915, sub-band 3 — Heltec WiFi LoRa 32 V3
 * (ESP32-S3 + SX1262), against a ChirpStack network server.
 *
 * This is a different stack from the sibling lr_fhss_tx project, and the two
 * cannot be merged. See README.md: Zephyr's LoRaWAN subsystem is built on
 * loramac-node, which has no LR-FHSS; LR-FHSS lives in lora-basics-modem,
 * which Zephyr does not wire to the LoRaWAN subsystem. One image, one stack.
 *
 * Joining runs on its own thread so the shell stays responsive while the radio
 * is busy — lorawan_join() blocks for the whole join transaction, which in
 * AU915 can be tens of seconds once the stack starts backing off.
 */

#include "lw.h"

#include <zephyr/device.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/lorawan/lorawan.h>

#include <errno.h>
#include <string.h>

LOG_MODULE_REGISTER(lorawan_join, CONFIG_LORAWAN_JOIN_LOG_LEVEL);

static const struct device *const radio = DEVICE_DT_GET(DT_ALIAS(lora0));

/* Session state. Written only by the join thread and the LoRaWAN callbacks. */
static struct lw_status s_status;
static struct k_mutex s_status_lock;

/* Raised by lw_request_join(); consumed by the join thread. */
static K_SEM_DEFINE(s_join_request, 0, 1);

/* Serialises uplinks against each other. */
static struct k_mutex s_tx_lock;

#define JOIN_THREAD_STACK_SIZE 4096
#define JOIN_THREAD_PRIORITY   5

/*
 * Retry backoff. The stack itself paces the individual join requests; this is
 * the gap between complete failed attempts, and it exists so a device that
 * cannot reach a gateway does not sit there transmitting forever.
 */
#define JOIN_RETRY_FIRST_S 10U
#define JOIN_RETRY_MAX_S   300U

void lw_status_get(struct lw_status *out)
{
	k_mutex_lock(&s_status_lock, K_FOREVER);
	*out = s_status;
	k_mutex_unlock(&s_status_lock);
}

void lw_request_join(void)
{
	k_sem_give(&s_join_request);
}

const char *lw_strerror(int err)
{
	switch (err) {
	case 0:
		return "ok";
	case -ETIMEDOUT:
		return "no join accept received";
	case -EINVAL:
		return "invalid parameters";
	case -ENOTCONN:
		return "not joined";
	case -EACCES:
		return "MAC busy or not started";
	case -EBUSY:
		return "MAC busy";
	case -EAGAIN:
		return "temporary failure, retry";
	case -ENOMSG:
		return "MAC command rejected";
	case -EMSGSIZE:
		return "payload too large for this datarate";
	case -ENOTSUP:
		return "unsupported";
	default:
		return "unknown";
	}
}

const char *lw_join_hint(int err)
{
	/*
	 * A timeout is by far the common outcome, and it is ambiguous by
	 * nature: the device heard nothing back, and it cannot tell whether it
	 * was never heard or the answer never came. The listed causes are in
	 * rough order of how often they turn out to be the one.
	 */
	if (err == -ETIMEDOUT) {
		return "device transmitted but heard no answer. Check, in order: "
		       "gateway on the same sub-band; DevEUI/JoinEUI/AppKey registered on "
		       "the server; antenna connected; gateway within range";
	}
	if (err == -EINVAL) {
		return "the MAC layer rejected the request — usually a malformed key or a "
		       "datarate the region does not allow";
	}

	return NULL;
}

/* ---- LoRaWAN callbacks ---------------------------------------------------- */

static void downlink_cb(uint8_t port, uint8_t flags, int16_t rssi, int8_t snr, uint8_t len,
			const uint8_t *data)
{
	k_mutex_lock(&s_status_lock, K_FOREVER);
	s_status.downlinks++;
	k_mutex_unlock(&s_status_lock);

	LOG_INF("downlink: port %u, %u bytes, RSSI %d dBm, SNR %d dB%s%s", port, len, rssi, snr,
		(flags & LORAWAN_DATA_PENDING) ? ", more pending" : "",
		(flags & LORAWAN_TIME_UPDATED) ? ", time updated" : "");

	if ((data != NULL) && (len > 0U)) {
		LOG_HEXDUMP_INF(data, len, "downlink payload");
	}
}

static void datarate_changed_cb(enum lorawan_datarate dr)
{
	uint8_t unused;
	uint8_t max_payload;

	lorawan_get_payload_sizes(&unused, &max_payload);

	k_mutex_lock(&s_status_lock, K_FOREVER);
	s_status.datarate = dr;
	s_status.max_payload = max_payload;
	k_mutex_unlock(&s_status_lock);

	LOG_INF("datarate now DR%d, max uplink payload %u bytes", dr, max_payload);
}

/* ---- Uplink --------------------------------------------------------------- */

int lw_uplink(uint8_t port, const uint8_t *data, uint8_t len, bool confirmed)
{
	int ret;
	bool joined;

	k_mutex_lock(&s_status_lock, K_FOREVER);
	joined = s_status.joined;
	k_mutex_unlock(&s_status_lock);

	if (!joined) {
		return -ENOTCONN;
	}

	k_mutex_lock(&s_tx_lock, K_FOREVER);
	ret = lorawan_send(port, (uint8_t *)data, len,
			   confirmed ? LORAWAN_MSG_CONFIRMED : LORAWAN_MSG_UNCONFIRMED);
	k_mutex_unlock(&s_tx_lock);

	k_mutex_lock(&s_status_lock, K_FOREVER);
	if (ret == 0) {
		s_status.uplinks_ok++;
	} else {
		s_status.uplinks_failed++;
	}
	k_mutex_unlock(&s_status_lock);

	if (ret == 0) {
		LOG_INF("uplink sent: port %u, %u bytes, %s", port, len,
			confirmed ? "confirmed" : "unconfirmed");
	} else {
		LOG_ERR("uplink failed: %d (%s)", ret, lw_strerror(ret));
	}

	return ret;
}

/* ---- Join ----------------------------------------------------------------- */

static int join_once(uint32_t attempt)
{
	const struct lw_identity *id = lw_identity_get();
	struct lorawan_join_config join_cfg;
	int64_t started = k_uptime_get();
	int ret;

	memset(&join_cfg, 0, sizeof(join_cfg));
	join_cfg.mode = LORAWAN_ACT_OTAA;
	join_cfg.dev_eui = (uint8_t *)id->dev_eui;
	join_cfg.otaa.join_eui = (uint8_t *)id->join_eui;
	join_cfg.otaa.app_key = (uint8_t *)id->app_key;
	/*
	 * LoRaWAN 1.0.x derives both session keys from the single AppKey, so
	 * the stack wants the same value in both slots. In 1.1 these are
	 * genuinely different keys.
	 */
	join_cfg.otaa.nwk_key = (uint8_t *)id->app_key;
	/*
	 * DevNonce is left at zero on purpose: with the settings-based NVM
	 * backend enabled (see prj.conf) the stack restores the real nonce
	 * from flash and ignores this field. That persistence is what stops
	 * ChirpStack rejecting every join after the first reboot.
	 */
	join_cfg.otaa.dev_nonce = 0U;

	LOG_INF("join attempt %u...", attempt);

	ret = lorawan_join(&join_cfg);

	if (ret == 0) {
		LOG_INF("JOINED after %u attempt%s, %lld ms", attempt, (attempt == 1U) ? "" : "s",
			k_uptime_get() - started);
	} else {
		const char *hint = lw_join_hint(ret);

		LOG_ERR("join attempt %u failed after %lld ms: %d (%s)", attempt,
			k_uptime_get() - started, ret, lw_strerror(ret));
		if (hint != NULL) {
			LOG_ERR("  %s", hint);
		}
	}

	return ret;
}

static void join_thread_entry(void *p1, void *p2, void *p3)
{
	uint32_t backoff_s = JOIN_RETRY_FIRST_S;

	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	for (;;) {
		uint32_t attempt;
		int ret;

		/* Wait for the initial request, or for `lw join` from the shell. */
		k_sem_take(&s_join_request, K_FOREVER);

		k_mutex_lock(&s_status_lock, K_FOREVER);
		s_status.joined = false;
		k_mutex_unlock(&s_status_lock);

		backoff_s = JOIN_RETRY_FIRST_S;

		for (;;) {
			k_mutex_lock(&s_status_lock, K_FOREVER);
			s_status.join_attempts++;
			attempt = s_status.join_attempts;
			k_mutex_unlock(&s_status_lock);

			ret = join_once(attempt);

			k_mutex_lock(&s_status_lock, K_FOREVER);
			s_status.last_join_err = ret;
			if (ret == 0) {
				s_status.joined = true;
				s_status.joined_at_ms = k_uptime_get();
			}
			k_mutex_unlock(&s_status_lock);

			if (ret == 0) {
				break;
			}

			LOG_INF("retrying in %u s", backoff_s);

			/*
			 * A shell-issued join during the wait cuts it short and
			 * restarts the sequence.
			 */
			if (k_sem_take(&s_join_request, K_SECONDS(backoff_s)) == 0) {
				LOG_INF("retry requested from the shell");
				backoff_s = JOIN_RETRY_FIRST_S;
				continue;
			}

			backoff_s = MIN(backoff_s * 2U, JOIN_RETRY_MAX_S);
		}
	}
}

K_THREAD_DEFINE(join_tid, JOIN_THREAD_STACK_SIZE, join_thread_entry, NULL, NULL, NULL,
		JOIN_THREAD_PRIORITY, 0, K_TICKS_FOREVER);

/* ---- Boot ----------------------------------------------------------------- */

static int lorawan_bring_up(void)
{
	uint16_t channels_mask[LW_AU915_MASK_WORDS];
	int ret;

	/*
	 * Order matters and is not interchangeable:
	 *
	 *   set_region  selects the regional parameters and the mask size
	 *   start       initialises the MAC, restores NVM, starts the stack
	 *   channels    can only be applied to a MAC that exists
	 *   join        must see the restricted mask, or it will transmit on
	 *               channels the gateway is not listening to
	 */
	ret = lorawan_set_region(LORAWAN_REGION_AU915);
	if (ret < 0) {
		LOG_ERR("lorawan_set_region failed: %d", ret);
		return ret;
	}

	ret = lorawan_start();
	if (ret < 0) {
		LOG_ERR("lorawan_start failed: %d", ret);
		return ret;
	}

	lw_au915_subband_mask(CONFIG_LORAWAN_JOIN_AU915_SUBBAND, channels_mask);

	ret = lorawan_set_channels_mask(channels_mask, LW_AU915_MASK_WORDS);
	if (ret < 0) {
		LOG_ERR("lorawan_set_channels_mask failed: %d — sub-band %u rejected", ret,
			CONFIG_LORAWAN_JOIN_AU915_SUBBAND);
		return ret;
	}

	lw_au915_log_subband(CONFIG_LORAWAN_JOIN_AU915_SUBBAND);
	LOG_INF("channel mask %04X %04X %04X %04X %04X %04X", channels_mask[0], channels_mask[1],
		channels_mask[2], channels_mask[3], channels_mask[4], channels_mask[5]);

	lorawan_enable_adr(IS_ENABLED(CONFIG_LORAWAN_JOIN_ADR));
	LOG_INF("ADR %s", IS_ENABLED(CONFIG_LORAWAN_JOIN_ADR) ? "enabled" : "disabled");

	lorawan_register_dr_changed_callback(datarate_changed_cb);

	static struct lorawan_downlink_cb dl_cb = {
		.port = LW_RECV_PORT_ANY,
		.cb = downlink_cb,
	};
	lorawan_register_downlink_callback(&dl_cb);

	return 0;
}

int main(void)
{
	int ret;

	k_mutex_init(&s_status_lock);
	k_mutex_init(&s_tx_lock);

	LOG_INF("=== LoRaWAN OTAA join — AU915 sub-band %u ===",
		CONFIG_LORAWAN_JOIN_AU915_SUBBAND);

	if (!device_is_ready(radio)) {
		LOG_ERR("radio %s not ready", radio->name);
		return -ENODEV;
	}
	LOG_INF("radio %s ready", radio->name);

	ret = lw_identity_resolve();
	if (ret != 0) {
		LOG_ERR("could not resolve credentials (%d) — fix the Kconfig values", ret);
		return ret;
	}
	lw_identity_log();

	ret = lorawan_bring_up();
	if (ret != 0) {
		return ret;
	}

	k_thread_name_set(join_tid, "lw_join");
	k_thread_start(join_tid);
	lw_request_join();

	LOG_INF("joining in the background — the shell is available now, try `lw status`");

	return 0;
}
