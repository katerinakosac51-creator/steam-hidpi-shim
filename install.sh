#!/bin/bash
# Install steam-hidpi-shim:
#   1. Builds the LD_PRELOAD shim → ~/.local/lib/libsteamscale.so
#   2. Installs the launcher    → ~/.local/bin/steam-scaled
#
# After running, launch Steam with: ~/.local/bin/steam-scaled
# (Or place ~/.local/bin on your PATH and run `steam-scaled` directly.)
#
# Override target paths with PREFIX (defaults to $HOME/.local).

set -euo pipefail

PREFIX="${PREFIX:-$HOME/.local}"
HERE="$(cd "$(dirname "$0")" && pwd)"

echo "==> Building libsteamscale.so"
mkdir -p "$PREFIX/lib"
gcc -shared -fPIC -O2 -static-libgcc -Wl,--no-undefined \
    "$HERE/src/steam-scale-shim.c" -ldl \
    -o "$PREFIX/lib/libsteamscale.so"
echo "    $PREFIX/lib/libsteamscale.so"

echo "==> Installing steam-scaled launcher"
mkdir -p "$PREFIX/bin"
install -m 755 "$HERE/bin/steam-scaled" "$PREFIX/bin/steam-scaled"
# Adjust the SHIM env hint to track this PREFIX install
sed -i "s|\$HOME/.local/lib/libsteamscale.so|$PREFIX/lib/libsteamscale.so|" \
    "$PREFIX/bin/steam-scaled"
echo "    $PREFIX/bin/steam-scaled"

echo
echo "Done. Launch Steam with:"
echo "    $PREFIX/bin/steam-scaled"
echo
echo "Optional env overrides:"
echo "    STEAM_SCALE_FACTOR=N.N    override scale (default 1.6)"
echo "    STEAM_SCALE_DEBUG=1       verbose shim logs in webhelper-linux.txt"
echo "    STEAM_BIN=/path/to/steam  pin the steam binary"
