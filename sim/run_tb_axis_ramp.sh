#!/usr/bin/env bash
# Simulate src/axis_ramp.vhd with its self-checking testbench (xsim, Vivado 2022.2).
# Git Bash (Windows) or Linux, from anywhere:
#
#   ./sim/run_tb_axis_ramp.sh
#
# PATH is changed only for this process. Outputs go to sim/work/ (ignored by git).
# Override the Xilinx install root with: XILINX_ROOT=/d/Xilinx ./sim/run_tb_axis_ramp.sh
set -euo pipefail

XILINX_ROOT="${XILINX_ROOT:-/c/Xilinx}"
export PATH="$XILINX_ROOT/Vivado/2022.2/bin:$PATH"

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) X=.bat ;;
  *)                    X=   ;;
esac

cd "$(dirname "${BASH_SOURCE[0]}")"
mkdir -p work
cd work

xvhdl$X ../../src/axis_ramp.vhd        > compile.txt
xvhdl$X --2008 ../tb_axis_ramp.vhd     >> compile.txt
xelab$X -debug off tb_axis_ramp -s tb_axis_ramp >> compile.txt
xsim$X tb_axis_ramp -R > sim.txt

grep -E "OK |FAIL|ERROR|TEST " sim.txt
grep -q "TEST PASSED" sim.txt
