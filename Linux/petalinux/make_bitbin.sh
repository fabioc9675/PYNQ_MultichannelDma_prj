#!/usr/bin/env bash
# Turn the bitstream inside the XSA into the .bit.bin that the Linux FPGA manager
# loads (fpgautil), with bootgen from Vitis. Run on the PC, in Git Bash, from anywhere.
#
#   Input : Products/mcdma_ramp_bd_wrapper.xsa
#   Output: Products/petalinux/mcdma_ramp.bit.bin
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
xsa="$repo/Products/mcdma_ramp_bd_wrapper.xsa"
out="$repo/Products/petalinux"

root=${XILINX_ROOT:-}
if [ -z "$root" ]; then
  for r in /c/Xilinx /d/Xilinx; do
    [ -d "$r/Vitis/2022.2/bin" ] && root=$r && break
  done
fi
bootgen="$root/Vitis/2022.2/bin/bootgen.bat"
[ -f "$bootgen" ] || { echo "bootgen not found (set XILINX_ROOT)"; exit 1; }
[ -f "$xsa" ] || { echo "No XSA at $xsa"; exit 1; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
unzip -q -o "$xsa" '*.bit' -d "$tmp"
mv "$tmp"/*.bit "$tmp/mcdma_ramp.bit"
printf 'all:\n{\n  mcdma_ramp.bit\n}\n' > "$tmp/mcdma_ramp.bif"

# -process_bitstream bin: byte-swapped bitstream without header, what the FPGA manager wants
(cd "$tmp" && cmd //c "$(cygpath -w "$bootgen")" -image mcdma_ramp.bif -arch zynq \
   -process_bitstream bin -w on)

mkdir -p "$out"
cp "$tmp/mcdma_ramp.bit.bin" "$out/"
cp "$repo/Products/xsa_version_mcdma_ramp.txt" "$out/version.txt" 2>/dev/null || true
echo "Ready: $out/mcdma_ramp.bit.bin"
ls -l "$out"
