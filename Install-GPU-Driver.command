#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "${SCRIPT_DIR}"

printf '\n==========================================================\n'
printf '  Strix Point Radeon macOS GPU Driver Installer (v1.1)\n'
printf '  Strix Point 核显驱动一键安装向导 (v1.1)\n'
printf '==========================================================\n\n'

./install.sh status || true

printf '\nReady to install from: %s\n' "${SCRIPT_DIR}"
printf '即将从以上目录安装驱动（将提示输入 macOS 登录密码）。\n'
printf 'Press [Enter] to install, or Ctrl+C to cancel / 按回车开始安装，按 Ctrl+C 取消: '
read -r confirm_key

sudo ./install.sh

printf '\nInstallation finished. Please reboot macOS to activate the driver.\n'
printf '安装已完成，请重启 macOS 使驱动生效。\n'
printf 'Press [Enter] to close this window / 按回车关闭窗口: '
read -r close_key
