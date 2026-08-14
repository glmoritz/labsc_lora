# lorawan_lrfhss — LoRaWAN carried by LR-FHSS, AU915

Heltec WiFi LoRa 32 V3 (ESP32-S3 + SX1262) on Semtech's **USP / LoRa Basics
Modem** stack, joining ChirpStack over OTAA and sending uplinks at **AU915 DR7,
which is LR-FHSS**.

## Why this stack, and why it supersedes the raw-PHY approach

`apps/lr_fhss_tx` transmits raw LR-FHSS frames. They are real LR-FHSS, but
nothing you own can decode them — the SX1262 cannot receive LR-FHSS, so the only
proof of transmission is a gateway or an SDR.

USP removes that problem entirely. In AU915, LBM maps DR7 to the LR_FHSS
modulation (`region_au_915.c`: `region_au_915_lr_fhss_dr_to_cr_bw` →
`LR_FHSS_V1_CR_1_3`, `LR_FHSS_V1_BW_1523438_HZ`). So pinning the uplink datarate
produces a **normal LoRaWAN uplink that happens to be carried by LR-FHSS** —
with a MAC header, demodulated by any LR-FHSS gateway, and visible in ChirpStack
as an ordinary frame at DR7.

That is the difference between transmitting LR-FHSS and being able to prove it.

The mechanism is `smtc_modem_adr_set_profile(SMTC_MODEM_ADR_PROFILE_CUSTOM, …)`
with a distribution of all-DR7 — see `LRFHSS_FORCE` in `src/main.c`. Set it to 0
to fall back to network-controlled ADR, which is worth doing first to prove the
link works before blaming the modulation.

## The one thing this stack will NOT do: pin a sub-band

LBM offers **no public API to select an AU915 sub-band before joining**. This is
deliberate, not an oversight: it implements the specified join behaviour —
`region_au_915_get_join_next_channel()` scans the whole 72-channel plan, and the
mask narrows only afterwards from the network's ChMask (`ch_mask_after_join_8ch`
→ `56ch` → `full`).

A sub-band 3 gateway therefore still works — the device finds it — but the join
takes longer than with a stack that lets you pin the mask up front, and you
cannot force it.

If pinning matters, `apps/lorawan_join` (Zephyr's LoRaWAN subsystem on
loramac-node) has `lorawan_set_channels_mask()` and pins sub-band 3 before the
join. It cannot do LR-FHSS. **The two projects are complementary, not
redundant.**

| | pin AU915 sub-band | LR-FHSS |
|---|---|---|
| `lorawan_join` (loramac-node) | yes | no |
| `lorawan_lrfhss` (USP / LBM) | no | yes, as DR7 |

## The overlay — required here, unlike the other projects

`boards/heltec_wifi_lora32_v3_esp32s3_procpu.overlay` is not optional.

The board's in-tree DTS describes the SX1262 with `compatible = "semtech,sx1262"`,
which binds **Zephyr's** driver. USP ships its own driver with its own binding,
`semtech,sx1262-new`, and a different property set. Same chip, same pins, two
incompatible bindings.

So the overlay disables the stock node, re-declares the radio under USP's
binding, points `chosen { zephyr,lorawan-transceiver }` at it, and carries the
LoRaWAN credentials in `zephyr,user` — which is where USP reads them from, at
build time.

Property names differ between the two bindings for the same hardware facts:

| Board DTS (Zephyr) | Overlay (USP) |
|---|---|
| `dio2-tx-enable` | `dio2-as-rf-switch` |
| `dio3-tcxo-voltage` | `dio3-as-tcxo-control` + `tcxo-voltage` |
| `tcxo-power-startup-delay-ms` | `tcxo-wakeup-time` |
| — | `reg-mode` (required; DCDC on the V3) |

### Credentials

DevEUI and JoinEUI are **all zeros as shipped** — fill in the DevEUI registered
on ChirpStack. There is no hwinfo fallback here: USP reads these from devicetree
at compile time. The AppKey is set to the one you gave.

## Two patches against USP

Both live at the **repo root** — `../../patches/`, applied to
`../../modules/usp_zephyr` by `../../setup.sh`, once for every app here.

**`0001` — `board.yml` schema.** Hit first by `apps/lorawan_uplink`:
`boards/seeed/xiao_nrf54l15/board.yml` lacks `full_name`, which this Zephyr's
schema rejects, and it breaks board resolution for *any* board.

**`0002` — `dev_env.cmake` LR-FHSS path.** Found here. `sx126x.cmake` correctly
defaults `LR_FHSS_SRC_PATH` to where the sources actually are, then includes a
`dev_env.cmake` that FORCE-overrides it to a nested `lr_fhss_driver/src` layout
that does not exist in the released `usp` tree:

```
Cannot find source file:
  .../sx126x_driver/src/lr_fhss_driver/src/lr_fhss_mac.c
```

It is a developer-environment leftover, and `sx126x.cmake` guards its inclusion
with `if(EXISTS ...)`, so deleting it restores the correct default. **This
breaks every SX126x build** at these commits. It went unnoticed because the
LR11xx path is unaffected — `lorawan_uplink` uses an LR1121 and never includes
`sx126x.cmake`.

## Modules

`../../modules/usp` and `../../modules/usp_zephyr`, shared with every app in
this repo — one clone, one patch set. Pinned to:

```
usp         351b2015350670eb4dfa3aec35eb04433e062654
usp_zephyr  bfacd435f53935ebea1a0e95fb877f4ede119985
```

These are the commits `apps/lorawan_uplink` was already verified against, which
is why sharing them cost nothing: both apps independently pinned the same pair.

## Gotcha: the `usp` log module

The USP subsystem `LOG_MODULE_DECLARE(usp, ...)`s but never registers it — the
application owns it. Omit `LOG_MODULE_REGISTER(usp, CONFIG_USP_LOG_LEVEL)` and
the build fails with an undefined reference to `log_dynamic_usp`, which does not
obviously point back at your `main.c`.

Similarly, with `CONFIG_USP_MAIN_THREAD=y` the USP thread calls
`lorawan_smtc_modem_hal_init()` and runs the engine loop itself. The application
must do neither. Init order is `SMTC_SW_PLATFORM_INIT()` → `smtc_rac_init()` →
`smtc_modem_init()`, and that order is required.

## Build

`../../setup.sh` must have been run once for the repo — it fetches the shared
submodules and applies both patches. Without patch 0002 nothing here compiles.

```bash
source /opt/toolchains/zephyr/zephyr-env.sh
cd /workspace/projects/labsc_lora/apps/lorawan_lrfhss
west build -p always -b heltec_wifi_lora32_v3/esp32s3/procpu .
```

Console/shell on `uart0`, 115200. The V3's CP2102 enumerates as `/dev/ttyUSB0`.

## Status

Builds clean for `heltec_wifi_lora32_v3/esp32s3/procpu`. Verified in the linked
image: the LR-FHSS chain (`lr_fhss_build_frame`, `sx126x_lr_fhss_handle_hop`,
`ral_sx126x_lr_fhss_init`), the AU915 region including the DR→LR-FHSS mapping
(`region_au_915_lr_fhss_dr_to_cr_bw`), and the LoRaWAN MAC (`lr1mac_core_init`,
`smtc_modem_join_network`).

**Not run on hardware** — no Heltec V3 was attached. Untested against a gateway.
First bench run should confirm, in order: the modem reaches `SMTC_MODEM_EVENT_RESET`
and configures; the join completes (expect it to be slower than a pinned-sub-band
stack); then that ChirpStack shows the uplinks arriving **at DR7**. That last
one is the whole point — if the frames arrive at another DR, the custom ADR
profile did not take.
