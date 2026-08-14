# Copyright (c) 2026 Guilherme Luiz Moritz
# SPDX-License-Identifier: Apache-2.0
#
# lorawan_join — OTAA join on AU915 sub-band 3, Heltec WiFi LoRa 32 V3.
# See README.md for why this cannot share an image with lr_fhss_tx.

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(lorawan_join C)

target_sources(app PRIVATE
  src/main.c
  src/lw_identity.c
  src/lw_shell.c
)
