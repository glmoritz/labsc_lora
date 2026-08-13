# Copyright (c) 2026 Guilherme Luiz Moritz
# SPDX-License-Identifier: Apache-2.0
#
# lr_fhss_tx — LR-FHSS transmit example for the Heltec WiFi LoRa 32 V3.
# See README.md for how this reaches the LR-FHSS layer under Zephyr's LoRa API.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lr_fhss_tx C)

target_sources(app PRIVATE
  src/main.c
  src/lr_fhss_tx.c
)

# No include directories to add. The headers this application needs from the
# LoRa Basics Modem module (ral.h, lr_fhss_v1_base_types.h) and from Zephyr's
# LBM LoRa driver (lbm_common.h) are put on the global include path by
# zephyr/modules/lora-basics-modem/sx126x.cmake and by the driver's own
# CMakeLists — so they resolve as long as CONFIG_LORA_MODULE_BACKEND_LORA_BASICS_MODEM
# is set. prj.conf sets it; it is not the default for the SX1262.
