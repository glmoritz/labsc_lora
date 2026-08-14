/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * Shell commands under `lw`. Everything here is diagnostic: the join runs on
 * its own thread whether or not anyone is at the console.
 */

#include "lw.h"

#include <zephyr/kernel.h>
#include <zephyr/lorawan/lorawan.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void print_hex(const struct shell *sh, const char *label, const uint8_t *buf, size_t len)
{
	char hex[(LW_APP_KEY_LEN * 2U) + 1U];

	(void)bin2hex(buf, len, hex, sizeof(hex));
	for (size_t i = 0; hex[i] != '\0'; i++) {
		hex[i] = (char)toupper((int)hex[i]);
	}

	shell_print(sh, "  %-8s %s", label, hex);
}

static int cmd_status(const struct shell *sh, size_t argc, char **argv)
{
	struct lw_status st;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	lw_status_get(&st);

	shell_print(sh, "session");
	if (st.joined) {
		shell_print(sh, "  state    JOINED (%lld s ago)",
			    (k_uptime_get() - st.joined_at_ms) / 1000);
	} else {
		shell_print(sh, "  state    NOT JOINED");
		if (st.last_join_err != 0) {
			const char *hint = lw_join_hint(st.last_join_err);

			shell_print(sh, "  last err %d (%s)", st.last_join_err,
				    lw_strerror(st.last_join_err));
			if (hint != NULL) {
				shell_print(sh, "  hint     %s", hint);
			}
		}
	}
	shell_print(sh, "  attempts %u", st.join_attempts);
	shell_print(sh, "  region   AU915 sub-band %u", CONFIG_LORAWAN_JOIN_AU915_SUBBAND);
	shell_print(sh, "  datarate DR%d, max uplink payload %u bytes", st.datarate,
		    st.max_payload);
	shell_print(sh, "  adr      %s", IS_ENABLED(CONFIG_LORAWAN_JOIN_ADR) ? "on" : "off");
	shell_print(sh, "traffic");
	shell_print(sh, "  uplinks  %u ok, %u failed", st.uplinks_ok, st.uplinks_failed);
	shell_print(sh, "  downlink %u", st.downlinks);

	return 0;
}

static int cmd_id(const struct shell *sh, size_t argc, char **argv)
{
	const struct lw_identity *id = lw_identity_get();

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	if (id == NULL) {
		shell_error(sh, "credentials not resolved");
		return -ENODEV;
	}

	shell_print(sh, "register these on the network server:");
	print_hex(sh, "DevEUI", id->dev_eui, sizeof(id->dev_eui));
	print_hex(sh, "JoinEUI", id->join_eui, sizeof(id->join_eui));
	/* Ends only — see the note in lw_identity.c. */
	shell_print(sh, "  %-8s %02X%02X............%02X%02X", "AppKey", id->app_key[0],
		    id->app_key[1], id->app_key[LW_APP_KEY_LEN - 2U],
		    id->app_key[LW_APP_KEY_LEN - 1U]);

	if (id->dev_eui_derived) {
		shell_warn(sh, "DevEUI is derived from the SoC ID, not configured");
	}

	return 0;
}

static int cmd_channels(const struct shell *sh, size_t argc, char **argv)
{
	uint16_t mask[LW_AU915_MASK_WORDS];
	uint8_t subband = CONFIG_LORAWAN_JOIN_AU915_SUBBAND;
	uint8_t first = (uint8_t)((subband - 1U) * 8U);
	uint8_t wide = (uint8_t)(64U + (subband - 1U));

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	lw_au915_subband_mask(subband, mask);

	shell_print(sh, "AU915 sub-band %u", subband);
	for (uint8_t ch = first; ch < (first + 8U); ch++) {
		shell_print(sh, "  ch %2u  %u Hz  125 kHz", ch, lw_au915_uplink_freq_hz(ch));
	}
	shell_print(sh, "  ch %2u  %u Hz  500 kHz", wide, lw_au915_uplink_freq_hz(wide));
	shell_print(sh, "  mask   %04X %04X %04X %04X %04X %04X", mask[0], mask[1], mask[2],
		    mask[3], mask[4], mask[5]);

	return 0;
}

static int cmd_join(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	shell_print(sh, "join requested; watch the log");
	lw_request_join();

	return 0;
}

static int cmd_send(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long port;
	const char *text;
	bool confirmed = false;
	size_t len;
	char *end;
	int ret;

	if ((argc < 3) || (argc > 4)) {
		shell_error(sh, "usage: lw send <port> <text> [confirmed]");
		return -EINVAL;
	}

	port = strtoul(argv[1], &end, 10);
	if ((*end != '\0') || (port < 1UL) || (port > 223UL)) {
		shell_error(sh, "port must be 1..223");
		return -EINVAL;
	}

	text = argv[2];
	len = strlen(text);
	if (len > UINT8_MAX) {
		shell_error(sh, "payload too long");
		return -EINVAL;
	}

	if (argc == 4) {
		if (strcmp(argv[3], "confirmed") == 0) {
			confirmed = true;
		} else {
			shell_error(sh, "third argument, if given, must be `confirmed`");
			return -EINVAL;
		}
	}

	ret = lw_uplink((uint8_t)port, (const uint8_t *)text, (uint8_t)len, confirmed);
	if (ret == -ENOTCONN) {
		shell_error(sh, "not joined — run `lw join` first");
		return ret;
	}
	if (ret != 0) {
		shell_error(sh, "send failed: %d (%s)", ret, lw_strerror(ret));
		return ret;
	}

	shell_print(sh, "sent %u bytes on port %lu (%s)", (unsigned int)len, port,
		    confirmed ? "confirmed" : "unconfirmed");

	return 0;
}

static int cmd_datarate(const struct shell *sh, size_t argc, char **argv)
{
	unsigned long dr;
	char *end;
	int ret;

	if (argc != 2) {
		shell_error(sh, "usage: lw dr <0..6>   (AU915 uplink datarates)");
		return -EINVAL;
	}

	dr = strtoul(argv[1], &end, 10);
	if ((*end != '\0') || (dr > 6UL)) {
		shell_error(sh, "AU915 uplink datarates are DR0..DR6");
		return -EINVAL;
	}

	ret = lorawan_set_datarate((enum lorawan_datarate)dr);
	if (ret != 0) {
		shell_error(sh, "failed: %d (%s)", ret, lw_strerror(ret));
		return ret;
	}

	shell_print(sh, "datarate set to DR%lu", dr);
	if (IS_ENABLED(CONFIG_LORAWAN_JOIN_ADR)) {
		shell_warn(sh, "ADR is on — the network server may override this");
	}

	return 0;
}

static int cmd_adr(const struct shell *sh, size_t argc, char **argv)
{
	bool enable;

	if (argc != 2) {
		shell_error(sh, "usage: lw adr <on|off>");
		return -EINVAL;
	}

	if (strcmp(argv[1], "on") == 0) {
		enable = true;
	} else if (strcmp(argv[1], "off") == 0) {
		enable = false;
	} else {
		shell_error(sh, "usage: lw adr <on|off>");
		return -EINVAL;
	}

	lorawan_enable_adr(enable);
	shell_print(sh, "ADR %s", enable ? "enabled" : "disabled");

	return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(
	lw_cmds,
	SHELL_CMD(status, NULL, "Session state, counters and last error", cmd_status),
	SHELL_CMD(id, NULL, "DevEUI / JoinEUI to register on the server", cmd_id),
	SHELL_CMD(channels, NULL, "Enabled AU915 channels and the mask", cmd_channels),
	SHELL_CMD(join, NULL, "Start or restart an OTAA join", cmd_join),
	SHELL_CMD_ARG(send, NULL, "send <port> <text> [confirmed]", cmd_send, 3, 1),
	SHELL_CMD_ARG(dr, NULL, "dr <0..6> — set the uplink datarate", cmd_datarate, 2, 0),
	SHELL_CMD_ARG(adr, NULL, "adr <on|off> — adaptive datarate", cmd_adr, 2, 0),
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(lw, &lw_cmds, "LoRaWAN join and diagnostics", NULL);
