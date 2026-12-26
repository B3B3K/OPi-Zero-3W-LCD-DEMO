# Orange Pi Zero 3W — 240×240 ST7789 LCD HAT Driver, 3-TTY Console, GBC/GBA Emulator & X11 Mirror

A lightweight (~5 MB RAM), dependency-free **native C userspace driver and multi-mode interface** for the **Waveshare 1.3-inch 240×240 IPS LCD HAT** (ST7789 SPI display + 5-way joystick + 3 side buttons) on the **Orange Pi Zero 3W** (Allwinner A733 / `sun60iw2`) and compatible 40-pin Linux SBCs.

---

## Features

1. **Native 3-TTY Color VT100 Terminal Console (Default Mode)**
   - Renders a razor-sharp `40×22` character grid (`6×10` cells) directly to the `240×240` IPS panel over SPI with dirty-row delta updates.
   - Spawns **3 concurrent, persistent login shells** (`TTY1`, `TTY2`, `TTY3`) under your non-root user, complete with 16/256-color & TrueColor ANSI SGR, UTF-8 box/meter glyphs, and alternate screen buffer (`htop`, `nano`, `vim`, `less`).
   - Smart **KEY3 `htop` / Kill toggle**: launches `htop` when the selected TTY is idle, and acts as a **"Kill foreground program"** button whenever `htop` (or another blocking command) is running.

2. **Top Smartphone-Style Hardware Notification Bar (`240×20 px`)**
   - **3 Terminal Indicator Dots:** Active terminal dot lights up **Green**; inactive dots stay **Silver**.
   - **Wi-Fi Icon:** **Green** when `wlan0` is associated with an IPv4 address, **Silver** otherwise.
   - **ADB / USB Gadget Icon:** **Green** when USB OTG FunctionFS ADB is `configured` and connected to a host, **Silver** otherwise.
   - **Bluetooth Icon:** **Green** when an active ACL device link (`hci*:*`) is connected, **Silver** otherwise.

3. **60 FPS Game Boy / Game Boy Color / GBA Emulator (`Libretro`)**
   - Built-in ROM browser (`SLOT 4` / `gbc` command) scanning `~/gba` for `.zip`, `.gbc`, `.gb`, and `.gba` files live (no restart needed when adding ROMs).
   - Dynamically loads `gambatte_libretro.so` (cycle-accurate GB/GBC with automatic GBC hardware colorization for monochrome GB titles) and `mgba_libretro.so` (GBA).
   - Sharp `1.5×` sub-pixel scaling (`160×144` → `240×216` centered on `240×240`) and automatic battery `.sav` SRAM persistence (`~/gba/saves/<rom>.sav`).

4. **Live X11 Desktop Mirror + Accelerated Joystick Mouse (`turnmeup`)**
   - Switch live into full X11 desktop mirroring (`XShm` shared-memory capture with box-area supersampling downscaler + native-resolution cursor overlay) by running `turnmeup`.
   - Headerless `dlopen` X11/XShm/XTest integration—compiles cleanly even on minimal images without `libx11-dev` headers installed.

---

## Hardware Pinout (40-Pin Header)

Plug the **Waveshare 1.3inch LCD HAT (240×240)** directly onto the 40-pin header:

| HAT Function | Physical Pin | RPi BCM | Orange Pi Zero 3W (A733) | Linux Device / `gpiochip` Offset |
| :--- | :---: | :---: | :---: | :--- |
| **SPI MOSI** | Pin 19 | BCM 10 | `PC2` (`MOSI.3`) | `/dev/spidev3.0` (`ALT5`) |
| **SPI SCLK** | Pin 23 | BCM 11 | `PC1` (`SCLK.3`) | `/dev/spidev3.0` (`ALT5`) |
| **SPI CS (CE0)** | Pin 24 | BCM 8 | `PC0` (`CE.0`) | `/dev/spidev3.0` (`ALT5`) |
| **LCD RST** | Pin 13 | BCM 27 | `PB1` | `/dev/gpiochip0` line `33` |
| **LCD BL** | Pin 18 | BCM 24 | `PL3` | `/dev/gpiochip1` line `3` (`GPIO 355`) |
| **LCD DC** | Pin 22 | BCM 25 | `PD0` | `/dev/gpiochip0` line `96` |
| **Joystick LEFT** | Pin 29 | BCM 5 | `PE12` | `/dev/gpiochip0` line `140` (Pull-Up) |
| **Joystick UP** | Pin 31 | BCM 6 | `PE13` | `/dev/gpiochip0` line `141` (Pull-Up) |
| **Joystick PRESS** | Pin 33 | BCM 13 | `PD3` | `/dev/gpiochip0` line `99` (Pull-Up) |
| **Joystick DOWN** | Pin 35 | BCM 19 | `PB6` | `/dev/gpiochip0` line `38` (Pull-Up) |
| **KEY3** (Bottom) | Pin 36 | BCM 16 | `PD2` | `/dev/gpiochip0` line `98` (Pull-Up) |
| **Joystick RIGHT** | Pin 37 | BCM 26 | `PD4` | `/dev/gpiochip0` line `100` (Pull-Up) |
| **KEY2** (Middle) | Pin 38 | BCM 20 | `PB8` | `/dev/gpiochip0` line `40` (Pull-Up) |
| **KEY1** (Top) | Pin 40 | BCM 21 | `PB7` | `/dev/gpiochip0` line `39` (Pull-Up) |

*(To port to another SBC, override the `GPIO_CHIP_*` / `PIN_OFFSET_*` macros in [`src/config.h`](src/config.h) or via `CFLAGS`.)*

---

## Controls Reference

| Control | 3-TTY Console Mode | GBC / GBA Menu | GBC / GBA In-Game | UI Desktop Mode (`turnmeup`) |
| :--- | :--- | :--- | :--- | :--- |
| **Joystick Directions** | Arrow Keys (`↑ ↓ ← →` + repeat) | Select Game (`↑ ↓`) | **D-Pad** (with diagonals) | Smooth Accelerated **Mouse** |
| **Joystick Press** | **Enter** | **Launch Selected Game** | **1 Tap = `Start`**<br>**2 Taps = `Select`** | **1 Tap = Left Click**<br>**2 Taps = Right Click**<br>**Hold = Hold Left Button (Drag)** |
| **KEY1** *(Top)* | Next Screen (`TTY1→2→3→GBC`) | Return to `TTY1` | Unused *(Hold **1.5s** to Save & Exit)* | `Ctrl + C` |
| **KEY2** *(Middle)* | Prev Screen (`GBC→TTY3→2→1`) | Return to `TTY3` | **`A` Button** | `Ctrl + V` |
| **KEY3** *(Bottom)* | Launch **`htop`** *(or **Kill** active fg app)* | — | **`B` Button** | `Alt + Tab` *(multi-tap cycles windows)* |

---

## Quick Start & Installation

```bash
git clone https://github.com/B3B3K/OPi-Zero-3W-LCD-DRIVER
cd OPi-Zero-3W-LCD-DRIVER
sudo ./install.sh
```

`install.sh` automatically:
1. Installs `build-essential`, `htop`, `unzip`, `libretro-gambatte`, and `libretro-mgba` (if missing).
2. Enables `overlays=spi3-cs0-cs1-spidev` in `/boot/orangepiEnv.txt` (if `/dev/spidev3.0` is not active yet).
3. Compiles and installs `/usr/local/bin/lcd-hat-desktop` plus helper commands (`turnmeup`, `gbc`, `gba`, `lcd-resolution`).
4. Creates `~/gba` (and `~/gba/saves`) and enables `lcd-hat-desktop.service` on boot.

### CLI Helper Commands
- `turnmeup` — Toggles between **3-TTY Console Mode** and **X11 UI Desktop Mode** (also accepts `turnmeup ui`, `turnmeup tty`, `turnmeup gbc`).
- `gbc` *(or `gba`)* — Jumps directly to the **GBC/GBA Game Menu** on the 240×240 screen.
- `sudo lcd-resolution 480x480` *(or `1280x720`)* — Resizes the X11 desktop live (`lcd-hat-desktop` adapts on the fly).

---

## Configuration (`/etc/default/lcd-hat-desktop`)

All runtime settings live in `/etc/default/lcd-hat-desktop`:

```ini
LCD_USER=orangepi
LCD_ROM_DIR=/home/orangepi/gba
LCD_SPI_DEV=/dev/spidev3.0
LCD_SPI_HZ=24000000
LCD_ROTATE=0          # 0, 90, 180, or 270 (rotates both display and joystick axes)
LCD_WIFI_IFACE=wlan0
LCD_UDC_NAME=         # Auto-detects /sys/class/udc/* when blank
DISPLAY=:1
XAUTHORITY=/home/orangepi/.Xauthority
```

Apply changes anytime with:
```bash
sudo systemctl restart lcd-hat-desktop.service
```

### Uninstall
```bash
sudo ./uninstall.sh
```

---

## Repository Layout

```text
orangepi-zero3w-lcd-hat/
├── Makefile
├── install.sh
├── uninstall.sh
├── LICENSE
├── README.md
├── scripts/
│   ├── gbc
│   ├── lcd-resolution
│   └── turnmeup
├── src/
│   ├── config.h        # 40-pin GPIO offsets & screen constants
│   ├── font5x7.h       # 5x7 font, status bar icons & cursor sprite
│   ├── st7789.h / .c   # Linux GPIO CDEV + ST7789 SPI delta renderer
│   ├── vt100.h / .c    # 3-PTY VT100/ANSI color terminal emulator
│   ├── emu_libretro.h / .c # 60 FPS Libretro GB/GBC/GBA frontend & .zip loader
│   ├── x11_mirror.h / .c   # Headerless dlopen XShm mirror & XTest input
│   └── main.c          # 200 Hz input state machine, status bar & frame loop
└── systemd/
    ├── lcd-hat-desktop.default
    └── lcd-hat-desktop.service
```

## License

Released under the [MIT License](LICENSE).
