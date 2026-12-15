#!/usr/bin/env bash
# Run Hog directives with Vivado 2022.2 from Git Bash (Windows) or Linux.
#
#   ./hog.sh CREATE mcdma                 # (re)create the Vivado project
#   ./hog.sh WORKFLOW -recreate mcdma     # recreate + synth + impl + bitstream + XSA
#   ./hog.sh HELP
#
# Nothing outside the repo is modified:
#   - PATH is changed only for this process (Hog spawns extra "vivado"
#     instances, e.g. to export the XSA, and they must be 2022.2).
#   - Board files come from <repo>/boards via tcl/vivado_init.tcl.
# Xilinx install root: $XILINX_ROOT if set, else the first of /c/Xilinx,
# /d/Xilinx that has Vivado 2022.2 (e.g. XILINX_ROOT=/e/Xilinx ./hog.sh ...).

set -euo pipefail

VIVADO_VERSION="2022.2"
if [ -z "${XILINX_ROOT:-}" ]; then
  XILINX_ROOT=/c/Xilinx
  for root in /c/Xilinx /d/Xilinx; do
    if [ -d "$root/Vivado/$VIVADO_VERSION/bin" ]; then
      XILINX_ROOT="$root"
      break
    fi
  done
fi
export PATH="$XILINX_ROOT/Vivado/$VIVADO_VERSION/bin:$XILINX_ROOT/Vitis/$VIVADO_VERSION/bin:$PATH"

cd "$(dirname "${BASH_SOURCE[0]}")"

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) VIVADO=vivado.bat ;;
  *)                    VIVADO=vivado ;;
esac

exec "$VIVADO" -mode batch -notrace -nojournal -nolog \
  -source tcl/vivado_init.tcl \
  -source Hog/Tcl/launch.tcl -tclargs "$@"
