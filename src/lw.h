/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * Shared definitions for the AU915 OTAA join example.
 */

#ifndef LW_H_
#define LW_H_

#include <zephyr/kernel.h>
#include <zephyr/lorawan/lorawan.h>

#include <stdbool.h>
#include <stdint.h>

#define LW_DEV_EUI_LEN  8U
#define LW_JOIN_EUI_LEN 8U
#define LW_APP_KEY_LEN  16U

/** Number of uint16_t words in an AU915 channel mask (72 channels). */
#define LW_AU915_MASK_WORDS 6U

/**
 * @brief Device credentials, resolved once at boot.
 *
 * All three come from Kconfig. The DevEUI additionally accepts an empty
 * setting, in which case it is derived from the SoC's unique hardware ID —
 * convenient on the bench, but it means the network server must be told what
 * this particular board decided to call itself. See @ref lw_identity_log.
 */
struct lw_identity {
	uint8_t dev_eui[LW_DEV_EUI_LEN];
	uint8_t join_eui[LW_JOIN_EUI_LEN];
	uint8_t app_key[LW_APP_KEY_LEN];
	/** True when the DevEUI came from hwinfo rather than Kconfig. */
	bool dev_eui_derived;
};

/**
 * @brief Resolve the credentials from Kconfig and hardware.
 *
 * @retval 0 on success
 * @retval -EINVAL if a configured key is not valid hex of the right length
 * @retval -ENODEV if the DevEUI was to be derived but hwinfo has no ID
 */
int lw_identity_resolve(void);

/** @brief The resolved credentials. NULL before lw_identity_resolve(). */
const struct lw_identity *lw_identity_get(void);

/** @brief Log the identity block: what to register on the network server. */
void lw_identity_log(void);

/**
 * @brief Build the AU915 channel mask for a sub-band.
 *
 * A sub-band is eight 125 kHz uplink channels plus the one 500 kHz channel
 * that shares their span. Sub-bands are numbered from 1, matching ChirpStack
 * and the LoRaWAN regional parameters.
 *
 * @param subband 1..8
 * @param mask    Filled in; pass to lorawan_set_channels_mask().
 */
void lw_au915_subband_mask(uint8_t subband, uint16_t mask[LW_AU915_MASK_WORDS]);

/** @brief Uplink centre frequency of an AU915 channel index (0..71), in Hz. */
uint32_t lw_au915_uplink_freq_hz(uint8_t channel);

/** @brief Log the enabled channels and their frequencies. */
void lw_au915_log_subband(uint8_t subband);

/** @brief Snapshot of the session, for the shell. */
struct lw_status {
	bool joined;
	uint32_t join_attempts;
	uint32_t uplinks_ok;
	uint32_t uplinks_failed;
	uint32_t downlinks;
	enum lorawan_datarate datarate;
	uint8_t max_payload;
	int64_t joined_at_ms;
	/** errno of the most recent failed join, 0 if none. */
	int last_join_err;
};

void lw_status_get(struct lw_status *out);

/** @brief Ask the join thread to (re)join. Returns immediately. */
void lw_request_join(void);

/**
 * @brief Send an uplink, refusing if the session is not joined.
 *
 * @retval 0 on success
 * @retval -ENOTCONN if not joined
 * @retval -errno from lorawan_send()
 */
int lw_uplink(uint8_t port, const uint8_t *data, uint8_t len, bool confirmed);

/** @brief Human-readable meaning of an errno from the LoRaWAN subsystem. */
const char *lw_strerror(int err);

/** @brief A likely cause and next step for a failed join, or NULL. */
const char *lw_join_hint(int err);

#endif /* LW_H_ */
