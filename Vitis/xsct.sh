#!/usr/bin/env bash
# Run Vitis 2022.2 XSCT from Git Bash with a SHORT PATH, only for this process.
#
#   ./xsct.sh platform.tcl ramp
#   ./xsct.sh app.tcl ramp
#   ./xsct.sh -eval "setws .; app build -name ramp_app"
#   ./xsct.sh run.tcl ramp
#
# Why: XSCT starts a headless Eclipse server, and before building that server
# runs "which sdscc" and reads only its stdout. "which" prints the whole PATH
# to stderr ("no sdscc in (...)"); if that message is longer than the ~4 KB
# pipe buffer, "which" blocks writing and Eclipse blocks reading, forever
# ("app build" hangs, an eclipse.exe and a which.exe stay alive). Vitis itself
# adds ~1.7 KB to PATH, so a normal Windows PATH of ~2.3 KB is already enough
# to hang. XSCT adds everything it needs (ARM toolchain, make, ...) by itself.
#
# Nothing outside the repo is modified: PATH changes only for xsct.bat and its
# children; your terminal keeps its own PATH.
# Install root: $XILINX_ROOT if set, else the first of /c/Xilinx, /d/Xilinx
# that has Vitis 2022.2.

set -euo pipefail

VITIS_VERSION="2022.2"

if [ -z "${XILINX_ROOT:-}" ]; then
  for root in /c/Xilinx /d/Xilinx; do
    if [ -f "$root/Vitis/$VITIS_VERSION/bin/xsct.bat" ]; then
      XILINX_ROOT="$root"
      break
    fi
  done
fi
XSCT="${XILINX_ROOT:-}/Vitis/$VITIS_VERSION/bin/xsct.bat"
if [ ! -f "$XSCT" ]; then
  echo "xsct.sh: Vitis $VITIS_VERSION not found in /c/Xilinx or /d/Xilinx;" \
       "set XILINX_ROOT (e.g. XILINX_ROOT=/e/Xilinx ./xsct.sh ...)" >&2
  exit 1
fi

WIN="$(cygpath -u "${SYSTEMROOT:-C:\\Windows}")"
SHORT_PATH="$(dirname "$XSCT"):/usr/bin:$WIN/system32:$WIN:$WIN/System32/Wbem:$WIN/System32/WindowsPowerShell/v1.0"

# The Tcl scripts use paths relative to this Vitis/ folder
cd "$(dirname "${BASH_SOURCE[0]}")"

PATH="$SHORT_PATH" exec "$XSCT" "$@"
