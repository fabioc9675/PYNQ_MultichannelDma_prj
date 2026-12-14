#!/usr/bin/env bash
# Extract the two files PYNQ needs to load the overlay (bitstream + hardware
# handoff) from the XSA that Hog copies to Products/.
#
#   ./PYNQ/get_overlay.sh        iteration 1 (loopback)
#     Input : Products/mcdma_bd_wrapper.xsa
#     Output: Products/pynq/mcdma.bit + mcdma.hwh
#   ./PYNQ/get_overlay.sh ramp   iteration 2 (PL ramps)
#     Input : Products/mcdma_ramp_bd_wrapper.xsa
#     Output: Products/pynq/mcdma_ramp.bit + mcdma_ramp.hwh
#
# The .bit and the .hwh need the same base name: PYNQ requires it.
# Usage (Git Bash, from the repo root).
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
case "${1:-}" in
  "")   name=mcdma;      ver=xsa_version.txt;            vout=version.txt ;;
  ramp) name=mcdma_ramp; ver=xsa_version_mcdma_ramp.txt; vout=mcdma_ramp_version.txt ;;
  *)    echo "Usage: $0 [ramp]"; exit 1 ;;
esac
xsa="$repo/Products/${name}_bd_wrapper.xsa"
out="$repo/Products/pynq"

if [ ! -f "$xsa" ]; then
  echo "No XSA at $xsa"
  echo "Build it first: ./hog.sh WORKFLOW -recreate $name"
  exit 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

unzip -q -o "$xsa" '*.bit' '*.hwh' -d "$tmp"
mkdir -p "$out"
cp "$tmp"/*.bit "$out/$name.bit"
cp "$tmp"/*.hwh "$out/$name.hwh"

if [ -f "$repo/Products/$ver" ]; then
  cp "$repo/Products/$ver" "$out/$vout"
fi

echo "Overlay files ready in $out:"
ls -l "$out"
