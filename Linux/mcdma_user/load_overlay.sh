#!/bin/bash
# Load mcdma_ramp.bit with PYNQ from the command line (no Jupyter). Run with sudo.
set -e
source /etc/profile.d/pynq_venv.sh
source /etc/profile.d/xrt_setup.sh 2>/dev/null || true
python3 -c "from pynq import Overlay; Overlay('${1:-/home/xilinx/jupyter_notebooks/mcdma_ramp/mcdma_ramp.bit}'); print('overlay loaded')"