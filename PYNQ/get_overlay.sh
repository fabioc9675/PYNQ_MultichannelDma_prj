#!/usr/bin/env bash
# Extract the two files PYNQ needs to load the overlay (bitstream + hardware
# handoff) from the XSA that Hog copies to Products/.
#
#   Input : Products/mcdma_bd_wrapper.xsa
#   Output: Products/pynq/mcdma.bit
#           Products/pynq/mcdma.hwh   (same base name: PYNQ requires it)
#
# Usage (Git Bash, from the repo root):  ./PYNQ/get_overlay.sh
set -euo pipefail

repo=$(cd "$(dirname "$0")/.." && pwd)
xsa="$repo/Products/mcdma_bd_wrapper.xsa"
out="$repo/Products/pynq"

if [ ! -f "$xsa" ]; then
  echo "No XSA at $xsa"
  echo "Build it first: ./hog.sh WORKFLOW -recreate mcdma"
  exit 1
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

unzip -q -o "$xsa" '*.bit' '*.hwh' -d "$tmp"
mkdir -p "$out"
cp "$tmp"/*.bit "$out/mcdma.bit"
cp "$tmp"/*.hwh "$out/mcdma.hwh"

if [ -f "$repo/Products/xsa_version.txt" ]; then
  cp "$repo/Products/xsa_version.txt" "$out/version.txt"
fi

echo "Overlay files ready in $out:"
ls -l "$out"
