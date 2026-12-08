#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
if [ "$#" -eq 0 ]; then
    exec /usr/bin/python3 -I -S "${SCRIPT_DIR}/scripts/install_gpu.py" install --pkg-root "${SCRIPT_DIR}"
fi
case "$1" in
    install|status|uninstall|rollback|-h|--help)
        exec /usr/bin/python3 -I -S "${SCRIPT_DIR}/scripts/install_gpu.py" "$@"
        ;;
    -*)
        exec /usr/bin/python3 -I -S "${SCRIPT_DIR}/scripts/install_gpu.py" install --pkg-root "${SCRIPT_DIR}" "$@"
        ;;
    *)
        exec /usr/bin/python3 -I -S "${SCRIPT_DIR}/scripts/install_gpu.py" "$@"
        ;;
esac
