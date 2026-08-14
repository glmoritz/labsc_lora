# Copyright (c) 2026 Guilherme Luiz Moritz
# SPDX-License-Identifier: Apache-2.0
#
# lorawan_lrfhss — LoRaWAN over LR-FHSS on the Heltec WiFi LoRa 32 V3, using
# Semtech's USP / LoRa Basics Modem stack. See README.md for why this stack and
# not Zephyr's own LoRaWAN subsystem.

cmake_minimum_required(VERSION 3.20.0)

# USP is two Zephyr modules that must both be registered:
#   - usp        : the C library (RAC lib + LoRa Basics Modem + radio drivers).
#                  cmake-ext/kconfig-ext, so usp_zephyr drives its build.
#   - usp_zephyr : the Zephyr glue (drivers, subsys, dts_root, board_root).
# Vendored rather than pulled by a west manifest, because this container bakes
# Zephyr into the image (west topdir = /opt/toolchains) and is not driven by a
# workspace manifest.
#
# They live at the REPO ROOT, shared with the other apps here — one clone and
# one patch set for the whole repo. Run ../../setup.sh once before building.
get_filename_component(LABSC_LORA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
list(APPEND ZEPHYR_EXTRA_MODULES
  ${LABSC_LORA_ROOT}/modules/usp
  ${LABSC_LORA_ROOT}/modules/usp_zephyr
)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lorawan_lrfhss C)

target_sources(app PRIVATE
  src/main.c
)

# Match the compile definitions of the LBM library (INTERFACE target exported
# by usp_zephyr); without them the LBM headers see a different configuration
# than the library was built with.
target_link_libraries(app PRIVATE lbm_compile_definitions)
