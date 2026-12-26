#!/bin/bash
set -e

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root: sudo ./install.sh"
    exit 1
fi

# Detect default non-root desktop/terminal user
TARGET_USER="${LCD_USER:-${SUDO_USER:-}}"
if [ -z "$TARGET_USER" ] || [ "$TARGET_USER" = "root" ]; then
    if id orangepi >/dev/null 2>&1; then
        TARGET_USER="orangepi"
    else
        TARGET_USER=$(awk -F: '$3 == 1000 {print $1; exit}' /etc/passwd)
    fi
fi
[ -z "$TARGET_USER" ] && TARGET_USER="root"
USER_HOME=$(getent passwd "$TARGET_USER" | cut -d: -f6)
[ -z "$USER_HOME" ] && USER_HOME="/root"

echo "==> Target user: ${TARGET_USER} (${USER_HOME})"

# Install build/runtime dependencies if missing
NEED_PKGS=""
command -v gcc   >/dev/null 2>&1 || NEED_PKGS="$NEED_PKGS build-essential"
command -v make  >/dev/null 2>&1 || NEED_PKGS="$NEED_PKGS make"
command -v htop  >/dev/null 2>&1 || NEED_PKGS="$NEED_PKGS htop"
command -v unzip >/dev/null 2>&1 || NEED_PKGS="$NEED_PKGS unzip"
[ -f /usr/lib/aarch64-linux-gnu/libretro/gambatte_libretro.so ] || NEED_PKGS="$NEED_PKGS libretro-gambatte"
[ -f /usr/lib/aarch64-linux-gnu/libretro/mgba_libretro.so ]     || NEED_PKGS="$NEED_PKGS libretro-mgba"

if [ -n "$NEED_PKGS" ] && command -v apt-get >/dev/null 2>&1; then
    echo "==> Installing required packages:${NEED_PKGS}"
    DEBIAN_FRONTEND=noninteractive apt-get update -qq
    DEBIAN_FRONTEND=noninteractive apt-get install -y $NEED_PKGS
fi

# Enable SPI3 spidev overlay on Orange Pi Zero 3W if /boot/orangepiEnv.txt exists
NEED_REBOOT=0
if [ -f /boot/orangepiEnv.txt ] && [ ! -e /dev/spidev3.0 ]; then
    if grep -q '^overlays=' /boot/orangepiEnv.txt; then
        grep -q 'spi3-cs0-cs1-spidev' /boot/orangepiEnv.txt || \
            sed -i 's/^overlays=\(.*\)/overlays=\1 spi3-cs0-cs1-spidev/' /boot/orangepiEnv.txt
    else
        echo "overlays=spi3-cs0-cs1-spidev" >> /boot/orangepiEnv.txt
    fi
    NEED_REBOOT=1
fi

echo "==> Building and installing lcd-hat-desktop..."
make clean
make
make install

# Personalize /etc/default/lcd-hat-desktop for detected user on fresh install
sed -i "s|^LCD_USER=.*|LCD_USER=${TARGET_USER}|" /etc/default/lcd-hat-desktop
sed -i "s|^LCD_ROM_DIR=.*|LCD_ROM_DIR=${USER_HOME}/gba|" /etc/default/lcd-hat-desktop
sed -i "s|^XAUTHORITY=.*|XAUTHORITY=${USER_HOME}/.Xauthority|" /etc/default/lcd-hat-desktop

mkdir -p "${USER_HOME}/gba/saves"
chown -R "${TARGET_USER}:${TARGET_USER}" "${USER_HOME}/gba" 2>/dev/null || true

if [ -d "${USER_HOME}/Desktop" ]; then
    cat << 'EOF' > "${USER_HOME}/Desktop/Back_to_TTY.desktop"
[Desktop Entry]
Version=1.0
Type=Application
Name=Back to TTY
Comment=Switch 240x240 LCD HAT back to 3-TTY Terminal Mode
Exec=/usr/local/bin/turnmeup tty
Icon=utilities-terminal
Terminal=false
StartupNotify=false
EOF
    chmod 755 "${USER_HOME}/Desktop/Back_to_TTY.desktop"
    chown "${TARGET_USER}:${TARGET_USER}" "${USER_HOME}/Desktop/Back_to_TTY.desktop" 2>/dev/null || true
fi

systemctl daemon-reload
systemctl enable lcd-hat-desktop.service

if [ "$NEED_REBOOT" -eq 1 ]; then
    echo "==> Enabled spi3-cs0-cs1-spidev in /boot/orangepiEnv.txt. Reboot once to activate /dev/spidev3.0!"
else
    systemctl restart lcd-hat-desktop.service
    echo "==> lcd-hat-desktop.service is active and running!"
fi
