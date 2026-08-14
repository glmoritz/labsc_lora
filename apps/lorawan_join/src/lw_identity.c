/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * Credentials and the AU915 channel plan.
 */

#include "lw.h"

#include <zephyr/drivers/hwinfo.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include <ctype.h>
#include <string.h>

LOG_MODULE_DECLARE(lorawan_join, CONFIG_LORAWAN_JOIN_LOG_LEVEL);

static struct lw_identity s_id;
static bool s_resolved;

/* Parse a Kconfig hex string into a fixed-size field. */
static int parse_hex(const char *hex, uint8_t *out, size_t out_len, const char *what)
{
	size_t hex_len = strlen(hex);

	if (hex_len != (out_len * 2U)) {
		LOG_ERR("%s must be %u hex digits, got %u", what, (unsigned int)(out_len * 2U),
			(unsigned int)hex_len);
		return -EINVAL;
	}

	if (hex2bin(hex, hex_len, out, out_len) != out_len) {
		LOG_ERR("%s is not valid hex", what);
		return -EINVAL;
	}

	return 0;
}

/*
 * Derive a DevEUI from the SoC's unique ID.
 *
 * Deterministic per board, which is what makes it usable: the same board keeps
 * the same DevEUI across reflashes, so the network server registration stays
 * valid. It is NOT an allocated EUI-64 from a registered OUI — fine on a bench,
 * wrong for anything shipped.
 */
static int derive_dev_eui(uint8_t *dev_eui)
{
	uint8_t hw_id[16];
	ssize_t len;

	len = hwinfo_get_device_id(hw_id, sizeof(hw_id));
	if (len <= 0) {
		LOG_ERR("hwinfo has no device ID (%d) and CONFIG_LORAWAN_JOIN_DEV_EUI is empty",
			(int)len);
		return -ENODEV;
	}

	memset(dev_eui, 0, LW_DEV_EUI_LEN);

	if ((size_t)len >= LW_DEV_EUI_LEN) {
		/* Take the last 8 bytes: the low end varies between parts. */
		memcpy(dev_eui, &hw_id[len - LW_DEV_EUI_LEN], LW_DEV_EUI_LEN);
	} else {
		memcpy(&dev_eui[LW_DEV_EUI_LEN - len], hw_id, len);
	}

	return 0;
}

int lw_identity_resolve(void)
{
	int ret;

	ret = parse_hex(CONFIG_LORAWAN_JOIN_APP_KEY, s_id.app_key, sizeof(s_id.app_key),
			"AppKey");
	if (ret != 0) {
		return ret;
	}

	ret = parse_hex(CONFIG_LORAWAN_JOIN_JOIN_EUI, s_id.join_eui, sizeof(s_id.join_eui),
			"JoinEUI");
	if (ret != 0) {
		return ret;
	}

	if (strlen(CONFIG_LORAWAN_JOIN_DEV_EUI) == 0U) {
		ret = derive_dev_eui(s_id.dev_eui);
		if (ret != 0) {
			return ret;
		}
		s_id.dev_eui_derived = true;
	} else {
		ret = parse_hex(CONFIG_LORAWAN_JOIN_DEV_EUI, s_id.dev_eui, sizeof(s_id.dev_eui),
				"DevEUI");
		if (ret != 0) {
			return ret;
		}
		s_id.dev_eui_derived = false;
	}

	s_resolved = true;
	return 0;
}

const struct lw_identity *lw_identity_get(void)
{
	return s_resolved ? &s_id : NULL;
}

/* Format a byte array as uppercase hex into a caller-provided buffer. */
static void hexstr(const uint8_t *buf, size_t len, char *out, size_t out_len)
{
	(void)bin2hex(buf, len, out, out_len);
	for (size_t i = 0; out[i] != '\0'; i++) {
		out[i] = (char)toupper((int)out[i]);
	}
}

void lw_identity_log(void)
{
	char dev_eui[(LW_DEV_EUI_LEN * 2U) + 1U];
	char join_eui[(LW_JOIN_EUI_LEN * 2U) + 1U];

	if (!s_resolved) {
		return;
	}

	hexstr(s_id.dev_eui, sizeof(s_id.dev_eui), dev_eui, sizeof(dev_eui));
	hexstr(s_id.join_eui, sizeof(s_id.join_eui), join_eui, sizeof(join_eui));

	LOG_INF("DevEUI  %s%s", dev_eui,
		s_id.dev_eui_derived ? "   <- derived from hwinfo" : "");
	LOG_INF("JoinEUI %s", join_eui);
	/*
	 * The AppKey is a credential. Only the ends are printed — enough to
	 * tell two keys apart when a join is being refused, not enough to lift
	 * the key off a console log or a screenshot.
	 */
	LOG_INF("AppKey  %02X%02X............%02X%02X", s_id.app_key[0], s_id.app_key[1],
		s_id.app_key[LW_APP_KEY_LEN - 2U], s_id.app_key[LW_APP_KEY_LEN - 1U]);

	if (s_id.dev_eui_derived) {
		LOG_WRN("DevEUI was derived, not configured — the network server must have "
			"THIS DevEUI registered or every join will be ignored");
	}
}

/*
 * ---------------------------------------------------------------------------
 * AU915 channel plan
 * ---------------------------------------------------------------------------
 * 72 uplink channels:
 *   0..63  125 kHz, 915.2 MHz + 200 kHz * n
 *   64..71 500 kHz, 915.9 MHz + 1.6 MHz * (n - 64)
 *
 * A sub-band is eight consecutive 125 kHz channels plus the 500 kHz channel
 * covering the same span. Sub-band S (numbered from 1) is therefore channels
 * 8*(S-1) .. 8*(S-1)+7, plus channel 64+(S-1).
 *
 * Sub-band 3 = channels 16..23 and channel 66
 *            = 918.4 .. 919.8 MHz, plus 919.1 MHz.
 *
 * Getting this wrong is the classic silent failure: the device transmits
 * happily on channels the gateway does not listen to, and every join times out
 * with nothing in the gateway log.
 */
void lw_au915_subband_mask(uint8_t subband, uint16_t mask[LW_AU915_MASK_WORDS])
{
	uint8_t first = (uint8_t)((subband - 1U) * 8U);

	memset(mask, 0, LW_AU915_MASK_WORDS * sizeof(uint16_t));

	/* Eight 125 kHz channels. `first` is a multiple of 8, so this byte-
	 * aligned shift lands on either the low or high half of one word.
	 */
	mask[first / 16U] = (uint16_t)(0x00FFU << (first % 16U));

	/* The matching 500 kHz channel, in the word holding channels 64..79. */
	mask[4] = (uint16_t)BIT(subband - 1U);
}

uint32_t lw_au915_uplink_freq_hz(uint8_t channel)
{
	if (channel < 64U) {
		return 915200000U + (200000U * (uint32_t)channel);
	}

	return 915900000U + (1600000U * (uint32_t)(channel - 64U));
}

void lw_au915_log_subband(uint8_t subband)
{
	uint8_t first = (uint8_t)((subband - 1U) * 8U);
	uint8_t wide = (uint8_t)(64U + (subband - 1U));

	LOG_INF("AU915 sub-band %u: channels %u-%u @ %u.%u-%u.%u MHz (125 kHz)", subband, first,
		(unsigned int)(first + 7U), lw_au915_uplink_freq_hz(first) / 1000000U,
		(lw_au915_uplink_freq_hz(first) / 100000U) % 10U,
		lw_au915_uplink_freq_hz(first + 7U) / 1000000U,
		(lw_au915_uplink_freq_hz(first + 7U) / 100000U) % 10U);
	LOG_INF("                 channel %u @ %u.%u MHz (500 kHz)", wide,
		lw_au915_uplink_freq_hz(wide) / 1000000U,
		(lw_au915_uplink_freq_hz(wide) / 100000U) % 10U);
}
