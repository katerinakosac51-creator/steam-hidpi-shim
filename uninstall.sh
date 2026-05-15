#!/bin/bash
# Uninstall steam-hidpi-shim files installed by install.sh.
set -euo pipefail
PREFIX="${PREFIX:-$HOME/.local}"
rm -fv "$PREFIX/lib/libsteamscale.so"
rm -fv "$PREFIX/bin/steam-scaled"
echo "Uninstalled. Steam will run unscaled on next launch via /usr/games/steam."
