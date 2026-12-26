#!/bin/bash
set -e

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root: sudo ./uninstall.sh"
    exit 1
fi

systemctl disable --now lcd-hat-desktop.service 2>/dev/null || true
make uninstall
systemctl daemon-reload
rm -f /run/lcd-hat-mode
echo "==> Uninstalled lcd-hat-desktop (kept /etc/default/lcd-hat-desktop and your ROMs/saves)."
