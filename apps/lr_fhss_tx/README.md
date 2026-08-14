# lr_fhss_tx — LR-FHSS transmit example

Sends a raw LR-FHSS frame every 10 seconds from a **Heltec WiFi LoRa 32 V3**
(ESP32-S3 + SX1262), and reports the hop sequence, hop count and elapsed time
for each one.

Not LoRaWAN: no join, no keys, no MAC header. Just a physical-layer frame — the
right thing when the question is whether LR-FHSS works on this board at all.

## Can the SX1262 do LR-FHSS? Yes, in one direction

**Transmit: yes.** **Receive: no, ever.** De-hopping an LR-FHSS signal is a
gateway-side job (SX1302/SX1303 and similar). Two of these boards will never
hear each other on LR-FHSS, no matter what the firmware does.

To confirm what you send you need an LR-FHSS-capable gateway or an SDR. The
board's own log is evidence that the radio *accepted and completed* the frame —
`build_frame` validates the parameters and the hop counter proves the radio
walked the sequence — but it is not evidence that anything decodable went out.

## Why there is no overlay

You asked for one; it turns out none is needed, and this is worth knowing
rather than working around.

Zephyr's in-tree board definition already carries a complete, correct SX1262
node — chip select, reset, busy, DIO1, the TCXO voltage and startup delay, and
the DIO2-driven RF switch. From
`zephyr/boards/heltec/heltec_wifi_lora32_v3/heltec_wifi_lora32_v3_procpu.dts`:

```dts
lora0: modem@0 {
        compatible = "semtech,sx1262";
        reg = <0>;
        reset-gpios = <&gpio0 12 (GPIO_OPEN_DRAIN | GPIO_ACTIVE_LOW)>;
        busy-gpios = <&gpio0 13 GPIO_ACTIVE_HIGH>;
        dio1-gpios = <&gpio0 14 GPIO_ACTIVE_HIGH>;
        dio2-tx-enable;
        dio3-tcxo-voltage = <SX126X_DIO3_TCXO_1V8>;
        tcxo-power-startup-delay-ms = <5>;
        spi-max-frequency = <4000000>;
};
```

with `aliases { lora0 = &lora0; }` already declared. Adding an overlay that
restates any of this would only create a second place to keep correct.

There is also nothing about LR-FHSS that *could* live in devicetree. Coding
rate, bandwidth, hop grid and sync word are chosen per transmission at runtime;
devicetree describes wiring, and the wiring is identical whether the radio
sends LoRa or LR-FHSS.

If you do move the radio or use a variant with different pins, drop a
`boards/heltec_wifi_lora32_v3_esp32s3_procpu.overlay` into this directory
overriding `&lora0` — the block above is the complete list of what there is to
override.

## Where LR-FHSS actually comes from

Zephyr's LoRa API (`zephyr/drivers/lora.h`) models LoRa only: bandwidth,
spreading factor, coding rate. LR-FHSS is a different modulation — GMSK at
488.28 bps hopped across a channel grid — with no representation in that API.
`lora_send()` cannot emit an LR-FHSS frame and no configuration will change
that.

The layer underneath is a different story. Zephyr can build its SX126x support
on either of two vendor stacks, and the choice decides whether LR-FHSS exists
in your image:

| Backend | LR-FHSS |
|---|---|
| `loramac-node` | absent from the tree |
| `lora-basics-modem` | `sx126x_lr_fhss.c`, `lr_fhss_mac.c`, the LR-FHSS half of `ral_sx126x.c` |

So `prj.conf` sets:

```
CONFIG_LORA_MODULE_BACKEND_LORA_BASICS_MODEM=y
```

**This is not the default for an SX1262** — the LBM default only applies to the
SX1268/LLCC68/SX1278, so an SX1262 silently gets `loramac-node`. That one line
is what puts the modulation in the build.

The module's `sx126x.cmake` also puts `ral.h` and `lr_fhss_v1_base_types.h` on
the global include path, and the LoRa driver's CMakeLists does the same for its
own `lbm_common.h`. Nothing is patched or vendored; `src/lr_fhss_tx.c` calls
what is already compiled into every image with this backend selected.

Verify it landed:

```bash
xtensa-espressif_esp32s3_zephyr-elf-nm build/zephyr/zephyr.elf | grep lr_fhss
```

You should see `lr_fhss_build_frame`, `sx126x_lr_fhss_handle_hop`,
`ral_sx126x_lr_fhss_init` and the Viterbi/LFSR tables.

## Reaching the radio

Two things come from the LoRa driver's private header, both by design:

- **`struct lbm_lora_config_common`**, documented in `lbm_common.h` as *"must be
  first element of device config"*. That contract is what lets the application
  recover the radio abstraction handle from the device pointer.
- **`lbm_driver_add_dio1_gpio_callback()`**, the driver's hook for a second
  consumer of the DIO1 interrupt. Zephyr's own LBM modem HAL uses the same
  hook — a supported entry point, not a back door.

### The one rule

The SX126x driver installs its own DIO1 handler at init. It stays harmless
because the work item it schedules switches on the driver's `modem_mode`, and
`MODE_SLEEP` — the value it holds until the Zephyr LoRa API is used — returns
before touching the radio.

> **Do not call `lora_send()`, `lora_recv()` or `lora_config()` on this device.**

Mix the two APIs on one radio and the driver's handler will start clearing the
interrupt status underneath a frame in flight, consuming the hop interrupt. The
transmission then stalls on a frequency it should have left.

The cost of coexistence is one `Unexpected modem mode (0)` warning per
interrupt. `CONFIG_LORA_LOG_LEVEL_ERR=y` keeps it off the console.

## Hops are the interesting part

LR-FHSS does not hop by itself. The radio stops at each hop boundary and raises
an interrupt, and firmware must write the next frequency before the frame can
continue. `lr_fhss_tx_send()` blocks and services those hops inline.

Two consequences:

- **The calling thread must not be starved for the duration of the frame.**
  Hops arrive roughly every 100 ms, so this is undemanding — but a busy
  cooperative thread at a higher priority will break a transmission.
- **A hopping frame reporting zero hops did not hop.** Usually the interrupt
  never arrived. The per-frame log prints the count for exactly this reason.

The transmit sequence in `src/lr_fhss_tx.c` mirrors LoRa Basics Modem's own
(`lr1_stack_mac_layer.c`, `radio_planner.c`) deliberately: LR-FHSS has ordering
requirements that are not obvious from the API, and the stack shipping with the
radio driver is the authority on them.

## Regional parameters

Selected by `LR_FHSS_REGION` at the top of `src/main.c`; **AU915 by default**,
the LoRaWAN region used in Brazil.

| Region | Centre | CR | Occupied width | Grid | Header blocks |
|---|---|---|---|---|---|
| EU868 (DR8) | 868.3 MHz | 1/3 | 136.7 kHz | 3906 Hz | 3 |
| US915 | 904.6 MHz | 1/3 | 1.523 MHz | 25391 Hz | 3 |
| AU915 (DR7) | 916.6 MHz | 1/3 | 1.523 MHz | 25391 Hz | 3 |

Sync word `2C 0F 79 95` in all three — LoRaWAN uses one value across regions.

Two of these are not free choices:

- **The grid is a property of the region.** The hop sequence generator only
  lands on legal channels if it matches.
- **`header_count` follows the coding rate:** 3 blocks for CR 1/3, 2 for CR 2/3.

Power defaults to a conservative **14 dBm**; the SX1262 will go to 22. Check
your local limits before raising it, and do not transmit without an antenna.

Nothing here makes the frame a LoRaWAN uplink — the parameters are borrowed
because an off-the-shelf gateway only demodulates what its region expects.
Deviate and you transmit something no receiver you own can decode.

## Build and flash

```bash
bash /workspace/scripts/zephyr-project.sh set projects/labsc_lora/apps/lr_fhss_tx
bash /workspace/scripts/zephyr-project.sh build
bash /workspace/scripts/zephyr-project.sh flash /dev/ttyUSB0
```

Or directly:

```bash
source /opt/toolchains/zephyr/zephyr-env.sh
cd /workspace/projects/labsc_lora/apps/lr_fhss_tx
west build -p always -b heltec_wifi_lora32_v3/esp32s3/procpu .
```

The V3 uses a **CP2102 USB-UART**, so it enumerates as `/dev/ttyUSB0` — not the
`/dev/ttyACM0` of the ESP32-C6 boards in this workspace, which have native
USB-Serial-JTAG. Console is `uart0` at 115200.

Expected output:

```
[00:00:00.4] <inf> main: LR-FHSS transmit example
[00:00:00.4] <inf> main: centre 916600000 Hz, 14 dBm, N hop sequences
[00:00:00.4] <inf> main: time on air for a 32 byte payload: ... ms
[00:00:01.0] <inf> main: frame 0 sent: 11 bytes, hop seq ..., ... hops, ... ms
```

## Status

Builds clean for `heltec_wifi_lora32_v3/esp32s3/procpu` and the full LR-FHSS
chain links into the image.

**Not yet run on hardware** — no Heltec V3 was attached when this was written
(only the ESP32-C6 on `/dev/ttyACM0`). The first bench run should confirm:

1. `hop sequences` is non-zero at boot — parameters accepted by the driver.
2. Each frame reports a **non-zero hop count**; if it is zero, the DIO1
   interrupt is not reaching the application.
3. Elapsed time per frame is close to the time on air logged at boot. A frame
   finishing far too quickly did not transmit what you think it did.
4. A gateway or SDR actually sees it — the only real proof.
