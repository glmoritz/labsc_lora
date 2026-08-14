#!/usr/bin/env bash
#
# Post-clone setup for labsc_lora — run ONCE for the whole repo, not per app.
#
#   1) fetch the USP submodules (usp + usp_zephyr), pinned to the commits every
#      app here was built and verified against;
#   2) apply the local patches those vendored modules need in order to build
#      against this container's Zephyr (main HEAD / 4.5-dev).
#
# Both patches are applied unconditionally, for every app:
#
#   0001  usp_zephyr's xiao_nrf54l15 board.yml is missing `full_name`, which the
#         newer board schema requires. The whole usp_zephyr board_root is
#         validated, so this aborts board resolution for ANY board.
#
#   0002  usp_drivers/dev_env.cmake FORCE-overrides LR_FHSS_SRC_PATH to a nested
#         layout that does not exist in the released tree, breaking EVERY SX126x
#         build. Only sx126x.cmake includes it (sx126x.cmake:23), so removing it
#         is a no-op for the LR11xx apps — lorawan_uplink is unaffected either
#         way. See apps/lorawan_lrfhss/README.md.
#
# Safe to re-run: patches are only applied if not already present.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$here"

echo "==> Initializing submodules (usp, usp_zephyr)…"
git submodule update --init --recursive

echo "==> Applying vendored-module patches to modules/usp_zephyr…"
shopt -s nullglob
for p in "$here"/patches/*.patch; do
    name="$(basename "$p")"
    if git -C modules/usp_zephyr apply --reverse --check "$p" >/dev/null 2>&1; then
        echo "    already applied: $name"
    elif git -C modules/usp_zephyr apply --check "$p" >/dev/null 2>&1; then
        git -C modules/usp_zephyr apply "$p"
        echo "    applied:         $name"
    else
        echo "    WARNING: could not apply $name (context changed?) — review manually"
    fi
done

echo "==> Done. Pick an app and build, e.g.:"
echo "    bash /workspace/scripts/zephyr-project.sh set   projects/labsc_lora/apps/lorawan_join"
echo "    bash /workspace/scripts/zephyr-project.sh build"
