#!/usr/bin/env bash
# Measure the throughput of ramp -> packet FIFO -> AXIS switch with the real Vivado IP.
# Git Bash (Windows) or Linux, from anywhere:
#
#   ./sim/run_tb_axis_chain.sh            # both switch arbitration modes
#   ./sim/run_tb_axis_chain.sh tlast      # only "arbitrate on TLAST" (the intended one)
#   ./sim/run_tb_axis_chain.sh word       # only "arbitrate after every transfer"
#
# Each mode creates a throw-away Vivado project in sim/work/chain_<mode> (ignored by git)
# and takes a few minutes. PATH is changed only for this process.
# Xilinx root: $XILINX_ROOT, else the first of /c/Xilinx, /d/Xilinx with Vivado 2022.2.
set -euo pipefail

if [ -z "${XILINX_ROOT:-}" ]; then
  XILINX_ROOT=/c/Xilinx
  for root in /c/Xilinx /d/Xilinx; do
    [ -d "$root/Vivado/2022.2/bin" ] && { XILINX_ROOT="$root"; break; }
  done
fi
export PATH="$XILINX_ROOT/Vivado/2022.2/bin:$PATH"

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) VIVADO=vivado.bat; X=.bat ;;
  *)                    VIVADO=vivado;     X=.sh ;;
esac

cd "$(dirname "${BASH_SOURCE[0]}")"
mkdir -p work
here="$(pwd)"

modes="${*:-tlast word}"
for arb in $modes; do
  # Vivado creates the IP and writes the xsim scripts; we run them here
  "$VIVADO" -mode batch -notrace -nojournal -log "work/chain_$arb.log" \
    -source tb_axis_chain.tcl -tclargs "$arb" > "work/chain_$arb.out"
  grep -E "^CONFIG " "work/chain_$arb.log"
  xs="work/chain_$arb/chain_$arb.sim/sim_1/behav/xsim"
  [ -f "$xs/compile$X" ] || { echo "No xsim scripts for $arb: see sim/work/chain_$arb.log"; exit 1; }
  ( cd "$xs" && ./compile$X > run.txt 2>&1 && ./elaborate$X >> run.txt 2>&1 \
      && ./simulate$X >> run.txt 2>&1 ) || { echo "xsim failed for $arb: see sim/$xs/run.txt"; exit 1; }
  grep -h "RESULT" "$xs/simulate.log" | sed "s/^/SIM ($arb): /"
  cd "$here"
done
