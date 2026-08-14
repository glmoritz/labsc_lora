/*
 * Copyright (c) 2026 Guilherme Luiz Moritz
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal LR-FHSS transmitter for SX126x radios under Zephyr.
 *
 * WHY THIS EXISTS
 * ---------------
 * Zephyr's LoRa API (zephyr/drivers/lora.h) only models LoRa: bandwidth,
 * spreading factor, coding rate. LR-FHSS is a different modulation — GMSK at
 * 488.28 bps hopped across a channel grid — and has no representation in that
 * API at all. lora_send() therefore cannot emit an LR-FHSS frame, and no
 * amount of devicetree will change that.
 *
 * What *is* available is the layer underneath. When the LoRa driver is built
 * on the LoRa Basics Modem backend, Zephyr compiles Semtech's radio driver
 * (sx126x_lr_fhss.c, lr_fhss_mac.c) and its abstraction layer (ral_sx126x.c),
 * and puts their headers on the global include path. Those carry the complete
 * LR-FHSS implementation. This module reaches past the Zephyr LoRa API and
 * drives that layer directly.
 *
 * TX ONLY — NOT A LIMITATION OF THIS CODE
 * ---------------------------------------
 * The SX1262 can transmit LR-FHSS but cannot receive it. That is the silicon:
 * de-hopping is a gateway-side job (SX1302/SX1303 and friends). Two of these
 * boards will never hear each other on LR-FHSS. To confirm what you send you
 * need an LR-FHSS-capable gateway or an SDR.
 */

#ifndef LR_FHSS_TX_H_
#define LR_FHSS_TX_H_

#include <zephyr/device.h>
#include <zephyr/kernel.h>

#include <stdint.h>

/*
 * Semtech's LR-FHSS parameter enums (lr_fhss_v1_cr_t, lr_fhss_v1_bw_t,
 * lr_fhss_v1_grid_t). On the include path courtesy of the LBM module's
 * sx126x.cmake — see the module note in README.md.
 */
#include "lr_fhss_v1_base_types.h"

/** Sync word length mandated by LR-FHSS v1. */
#define LR_FHSS_TX_SYNC_WORD_LEN 4U

/**
 * @brief Physical-layer settings for one LR-FHSS transmitter.
 *
 * These are radio settings, not LoRaWAN settings — nothing here joins a
 * network or wraps the payload in a MAC frame. The values are still worth
 * matching to a LoRaWAN region if you want a real gateway to decode the
 * frame; see the presets in main.c.
 */
struct lr_fhss_tx_params {
	/** Centre of the occupied channel width, in Hz. */
	uint32_t center_freq_hz;
	/** Requested output power in dBm. The driver's BSP clamps to the PA. */
	int8_t tx_power_dbm;
	/** Forward error correction rate. */
	lr_fhss_v1_cr_t cr;
	/** Occupied channel width. */
	lr_fhss_v1_bw_t bw;
	/** Hop grid spacing. Must match the region: 3906 Hz EU, 25391 Hz US/AU. */
	lr_fhss_v1_grid_t grid;
	/** Header block repetitions: 3 for CR 1/3, 2 for CR 2/3. */
	uint8_t header_count;
	/**
	 * Per-device frequency offset in grid units, to spread collisions
	 * across a fleet. Range depends on the grid: [-4, 3] for 3906 Hz,
	 * [-26, 25] for 25391 Hz.
	 */
	int8_t device_offset;
	/** Hop between grid positions. False parks the frame on one frequency. */
	bool enable_hopping;
	/** 4-byte sync word. Copied on init; the caller's buffer is not kept. */
	const uint8_t *sync_word;
};

/**
 * @brief Bind to a radio and install the hop interrupt handler.
 *
 * @param dev    An SX126x device built on the LoRa Basics Modem backend.
 * @param params Physical-layer settings. Copied.
 *
 * @retval 0 on success
 * @retval -ENODEV if @p dev is not ready
 * @retval -EINVAL on a malformed parameter set
 * @retval -errno from the GPIO layer
 */
int lr_fhss_tx_init(const struct device *dev, const struct lr_fhss_tx_params *params);

/**
 * @brief Number of distinct hop sequences available for these parameters.
 *
 * Pick a transmission's sequence ID uniformly from [0, count).
 */
int lr_fhss_tx_hop_sequence_count(unsigned int *count);

/**
 * @brief Time on air of a frame carrying @p payload_len bytes, in ms.
 *
 * LR-FHSS is slow — expect hundreds of ms even for a short payload. Use this
 * to size the send timeout and to keep inside a duty-cycle budget.
 */
int lr_fhss_tx_time_on_air_ms(uint16_t payload_len, uint32_t *toa_ms);

/**
 * @brief Transmit one LR-FHSS frame, blocking until it is done.
 *
 * Services the radio's hop interrupts inline while it waits, so the calling
 * thread must not be starved for the duration of the frame. Hops arrive
 * roughly every 100 ms, so this is undemanding, but a busy cooperative thread
 * at a higher priority will break the transmission.
 *
 * @param payload          Application bytes. LR-FHSS adds its own header.
 * @param len              Payload length. The built frame must fit 255 bytes.
 * @param hop_sequence_id  Sequence to follow; see lr_fhss_tx_hop_sequence_count().
 * @param timeout          Upper bound on the whole transmission.
 *
 * @retval 0 on success
 * @retval -ENODEV if lr_fhss_tx_init() has not run
 * @retval -EINVAL on a bad payload or a frame the parameters cannot carry
 * @retval -EIO on a radio access failure
 * @retval -ETIMEDOUT if the frame did not complete within @p timeout
 */
int lr_fhss_tx_send(const uint8_t *payload, uint16_t len, uint16_t hop_sequence_id,
		    k_timeout_t timeout);

/**
 * @brief Hops serviced during the most recent successful transmission.
 *
 * A useful sanity check: a hopping frame that reports zero hops did not hop,
 * which usually means the interrupt never arrived.
 */
uint32_t lr_fhss_tx_last_hop_count(void);

#endif /* LR_FHSS_TX_H_ */
