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
# Override the Xilinx install root with: XILINX_ROOT=/d/Xilinx ./hog.sh ...

set -euo pipefail

XILINX_ROOT="${XILINX_ROOT:-/c/Xilinx}"
VIVADO_VERSION="2022.2"
export PATH="$XILINX_ROOT/Vivado/$VIVADO_VERSION/bin:$XILINX_ROOT/Vitis/$VIVADO_VERSION/bin:$PATH"

cd "$(dirname "${BASH_SOURCE[0]}")"

case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) VIVADO=vivado.bat ;;
  *)                    VIVADO=vivado ;;
esac

exec "$VIVADO" -mode batch -notrace -nojournal -nolog \
  -source tcl/vivado_init.tcl \
  -source Hog/Tcl/launch.tcl -tclargs "$@"
