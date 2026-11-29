#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
exec /usr/bin/python3 -I -S "${SCRIPT_DIR}/scripts/install_gpu.py" "$@"
