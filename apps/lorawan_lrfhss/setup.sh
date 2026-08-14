#!/usr/bin/env bash
#
# Post-clone setup for lorawan_lrfhss.
#
#   1) fetch the USP submodules (usp + usp_zephyr, pinned to the commits this
#      project was built and verified against)
#   2) apply the local patches those vendored modules need to build against
#      this container's Zephyr (main HEAD / 4.5-dev). See patches/ and README.md
#      for why each one exists; 0002 in particular breaks EVERY SX126x build,
#      so nothing here compiles without it.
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

echo "==> Done. Build with:"
echo "    bash /workspace/scripts/zephyr-project.sh set projects/lorawan_lrfhss"
echo "    bash /workspace/scripts/zephyr-project.sh build"
