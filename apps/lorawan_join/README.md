# lorawan_join — OTAA join on AU915 sub-band 3

LoRaWAN OTAA join against ChirpStack, on a **Heltec WiFi LoRa 32 V3**
(ESP32-S3 + SX1262), with a shell for watching and poking at the session.

## First: no, the LR-FHSS example was not using the LoRaWAN stack

`lr_fhss_tx` transmits raw physical-layer frames. No join, no keys, no MAC
header. That was deliberate, and it is not a shortcut that can be undone by
adding `CONFIG_LORAWAN=y` — the two stacks are mutually exclusive in one image:

| | LR-FHSS | LoRaWAN |
|---|---|---|
| `loramac-node` | absent from the tree | Zephyr's `subsys/lorawan` |
| `lora-basics-modem` | full implementation | **no Zephyr binding** |

`subsys/lorawan/CMakeLists.txt` adds its implementation directory under
`add_subdirectory_ifdef(CONFIG_LORA_MODULE_BACKEND_LORAMAC_NODE ...)` and has no
lora-basics-modem branch. Meanwhile Zephyr's LBM glue
(`zephyr/modules/lora-basics-modem/sx126x.cmake`) compiles the *radio drivers*
only — not the LBM LoRaWAN core (`lr1mac`, `smtc_real`, `radio_planner`), which
is where LBM's own LoRaWAN lives.

So this Zephyr gives you **either** LoRaWAN **or** LR-FHSS, never both, and
these are two projects rather than one with a Kconfig switch.

Closing that gap means vendoring the LBM modem core as a Zephyr module and
providing its HAL — which is what `apps/lorawan_uplink` already does for the
LR1121, via the USP modules. That is the path if you eventually want LR-FHSS
*as a LoRaWAN datarate* (AU915 DR7) rather than as a raw frame.

## Configuration

Everything is in `Kconfig`; defaults are set for your setup.

| Setting | Default |
|---|---|
| `LORAWAN_JOIN_AU915_SUBBAND` | `3` |
| `LORAWAN_JOIN_APP_KEY` | `a1b2c3d4e5f67890a1b2c3d4e5f67890` |
| `LORAWAN_JOIN_JOIN_EUI` | all zeros |
| `LORAWAN_JOIN_DEV_EUI` | empty → derived from the SoC ID |
| `LORAWAN_JOIN_ADR` | on |

### The DevEUI needs your attention

You gave an AppKey but no DevEUI, so the firmware derives one from the ESP32-S3
unique hardware ID. That is stable across reflashes of the same board, so a
registration stays valid — but **ChirpStack must have that exact DevEUI
registered**, or every join is silently ignored.

It is printed at boot and by `lw id`:

```
lw:~$ lw id
register these on the network server:
  DevEUI   A1B2C3D4E5F60000
  JoinEUI  0000000000000000
  AppKey   A1B2............7890
[00:00:00.412] <wrn> lorawan_join: DevEUI is derived from the SoC ID, not configured
```

Copy it into ChirpStack, or pin the DevEUI you already registered:

```
CONFIG_LORAWAN_JOIN_DEV_EUI="70b3d57ed0001234"
```

The AppKey is printed as first and last two bytes only — enough to tell two keys
apart when a join is being refused, not enough to lift off a screenshot.

## Sub-band 3, concretely

A sub-band is eight 125 kHz uplink channels plus the 500 kHz channel covering
the same span. Numbered from 1, as in ChirpStack:

> sub-band S = channels `8*(S-1) .. 8*(S-1)+7`, plus channel `64+(S-1)`

Sub-band 3 is therefore channels **16–23** (918.4–919.8 MHz) plus channel
**66** (919.1 MHz), which the firmware computes rather than hardcodes:

```
lw:~$ lw channels
AU915 sub-band 3
  ch 16  918400000 Hz  125 kHz
  ...
  ch 23  919800000 Hz  125 kHz
  ch 66  919100000 Hz  500 kHz
  mask   0000 00FF 0000 0000 0004 0000
```

Cross-check: the same code produces `FF00 0000 0000 0000 0002 0000` for
sub-band 2 — the mask every TTN/ChirpStack US915 guide quotes.

**This must match the gateway.** A mismatch is the classic silent failure: the
device transmits happily on channels nobody listens to, every join times out,
and the gateway log stays empty because it genuinely never heard anything.

The call order in `lorawan_bring_up()` is not interchangeable:

```c
lorawan_set_region(LORAWAN_REGION_AU915);  /* selects the mask size too */
lorawan_start();                           /* MAC must exist first     */
lorawan_set_channels_mask(mask, 6);        /* then restrict it         */
lorawan_join(&cfg);                        /* join sees the restriction */
```

Set the mask before `lorawan_start()` and it goes nowhere; set it after
`lorawan_join()` and the join already went out on all 72 channels.

## DevNonce persistence — the reboot trap

Since LoRaWAN 1.0.4 the DevNonce must increase on every OTAA join with the same
EUI, and the network server **must** reject a repeat. Without persistence the
nonce restarts from the same value at every boot, so:

- the first join after flashing works
- every join after that is silently dropped by ChirpStack
- it looks exactly like a radio problem, and is not one

`prj.conf` therefore enables the settings-based NVM backend, which keeps the MAC
context — DevNonce included — in the board's `storage` flash partition:

```
CONFIG_LORAWAN_NVM_SETTINGS=y
CONFIG_SETTINGS=y / CONFIG_SETTINGS_NVS=y / CONFIG_NVS=y / CONFIG_FLASH_MAP=y
```

If you ever need a clean slate — a device deleted and recreated on the server —
erase the storage partition rather than fighting the symptom.

## The shell

Log and shell share `uart0`, with the log routed through the shell
(`CONFIG_SHELL_LOG_BACKEND=y`) so a join stays watchable while you type.

| Command | Does |
|---|---|
| `lw status` | join state, attempts, counters, last error **and a hint** |
| `lw id` | DevEUI / JoinEUI to register |
| `lw channels` | enabled channels, frequencies, mask |
| `lw join` | start or restart a join; interrupts the retry backoff |
| `lw send <port> <text> [confirmed]` | uplink |
| `lw dr <0..6>` | fix the uplink datarate |
| `lw adr <on\|off>` | adaptive datarate |
| `kernel threads` | is `lw_join` waiting on the radio, or wedged? |

Joining runs on its own thread, so the shell answers immediately even while
`lorawan_join()` is blocked — which it will be, for tens of seconds once the
stack starts backing off. Retries are automatic with exponential backoff from
10 s to 5 min; `lw join` cuts the wait short.

A failed join says what it means:

```
<err> lorawan_join: join attempt 1 failed after 12045 ms: -116 (no join accept received)
<err> lorawan_join:   device transmitted but heard no answer. Check, in order:
      gateway on the same sub-band; DevEUI/JoinEUI/AppKey registered on the
      server; antenna connected; gateway within range
```

That ordering is deliberate: a timeout is ambiguous by nature — the device
cannot tell "never heard" from "answer never came" — and the listed causes are
in rough order of how often they turn out to be the one.

`CONFIG_LORAWAN_LOG_LEVEL_DBG=y` also puts the stack's own view of the join
transaction on the console.

## Build and flash

```bash
bash /workspace/scripts/zephyr-project.sh set projects/labsc_lora/apps/lorawan_join
bash /workspace/scripts/zephyr-project.sh build
bash /workspace/scripts/zephyr-project.sh flash /dev/ttyUSB0
```

The V3 uses a **CP2102**, so it enumerates as `/dev/ttyUSB0` — not the
`/dev/ttyACM0` of this workspace's ESP32-C6 boards. Console 115200 8N1.

## On the ChirpStack side

- Device profile region **AU915**, LoRaWAN **1.0.x** (the firmware feeds the
  AppKey as both AppKey and NwkKey, which is 1.0.x behaviour)
- Activation **OTAA**, AppKey as configured
- The DevEUI the firmware prints
- Gateway on **sub-band 3** — channels 16–23

## Status

Builds clean, no warnings. Verified in the linked image: AU915 region tables,
loramac-node backend, settings-based NVM, and the app's own symbols.

The sub-band mask generator was checked against all 8 sub-bands, and its
sub-band 2 output matches the published US915/AU915 value.

**Not yet run on hardware** — no Heltec V3 was attached (only the ESP32-C6 on
`/dev/ttyACM0`). Untested against a live gateway; the first bench run should
confirm the DevEUI printed at boot matches the registration, and that
`lw channels` matches the gateway's plan.
