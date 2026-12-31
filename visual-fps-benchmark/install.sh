#!/bin/bash
set -e

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root: sudo ./install.sh"
    exit 1
fi

cd "$(dirname "$0")"
make
make install

install -m 0644 FPS_Benchmark.desktop /usr/share/applications/opi-fps-bench.desktop
if [ -d /home/orangepi/Desktop ]; then
    install -m 0755 -o orangepi -g orangepi FPS_Benchmark.desktop /home/orangepi/Desktop/FPS_Benchmark.desktop
fi

echo "==> Installed /usr/local/bin/opi-fps-bench and Desktop launcher!"
