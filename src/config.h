#ifndef LCD_HAT_CONFIG_H
#define LCD_HAT_CONFIG_H

/* Display Geometry */
#define LCD_W       240
#define LCD_H       240
#define BAR_H       20
#define TERM_Y0     20
#define CELL_W      6
#define CELL_H      10
#define TERM_COLS   40  /* 40 * 6  = 240 px */
#define TERM_ROWS   22  /* 22 * 10 = 220 px (+ 20 px notification bar = 240 px) */

/* Terminal & Emulator Slots */
#define MAX_TTYS    3
#define SLOT_GBC    3
#define TOTAL_SLOTS 4   /* 0=TTY1, 1=TTY2, 2=TTY3, 3=GBC/GBA Menu */

/* Runtime IPC Mode File */
#define DEFAULT_MODE_FILE "/run/lcd-hat-mode"

/*
 * Default Orange Pi Zero 3W (Allwinner A733 / sun60iw2) 40-pin Header Mapping
 * for Waveshare 1.3inch 240x240 ST7789 IPS LCD HAT:
 *
 *   Signal     | Phys Pin | RPi BCM | A733 Pin | Chip          | Line Offset
 *   -----------+----------+---------+----------+---------------+------------
 *   SPI3 MOSI  | Pin 19   | BCM 10  | PC2      | spidev3.0     | (ALT5)
 *   SPI3 SCLK  | Pin 23   | BCM 11  | PC1      | spidev3.0     | (ALT5)
 *   SPI3 CS0   | Pin 24   | BCM 8   | PC0      | spidev3.0     | (ALT5)
 *   LCD RST    | Pin 13   | BCM 27  | PB1      | /dev/gpiochip0| 33
 *   LCD BL     | Pin 18   | BCM 24  | PL3      | /dev/gpiochip1| 3  (355-352)
 *   LCD DC     | Pin 22   | BCM 25  | PD0      | /dev/gpiochip0| 96
 *   JOY LEFT   | Pin 29   | BCM 5   | PE12     | /dev/gpiochip0| 140
 *   JOY UP     | Pin 31   | BCM 6   | PE13     | /dev/gpiochip0| 141
 *   JOY PRESS  | Pin 33   | BCM 13  | PD3      | /dev/gpiochip0| 99
 *   JOY DOWN   | Pin 35   | BCM 19  | PB6      | /dev/gpiochip0| 38
 *   KEY3       | Pin 36   | BCM 16  | PD2      | /dev/gpiochip0| 98
 *   JOY RIGHT  | Pin 37   | BCM 26  | PD4      | /dev/gpiochip0| 100
 *   KEY2       | Pin 38   | BCM 20  | PB8      | /dev/gpiochip0| 40
 *   KEY1       | Pin 40   | BCM 21  | PB7      | /dev/gpiochip0| 39
 */
#ifndef GPIO_CHIP_MAIN
#define GPIO_CHIP_MAIN "/dev/gpiochip0"
#endif

#ifndef GPIO_CHIP_BL
#define GPIO_CHIP_BL   "/dev/gpiochip1"
#endif

#ifndef PIN_OFFSET_RST
#define PIN_OFFSET_RST       33
#endif
#ifndef PIN_OFFSET_DC
#define PIN_OFFSET_DC        96
#endif
#ifndef PIN_OFFSET_BL
#define PIN_OFFSET_BL        3
#endif

#ifndef PIN_OFFSET_JOY_UP
#define PIN_OFFSET_JOY_UP    141
#endif
#ifndef PIN_OFFSET_JOY_DOWN
#define PIN_OFFSET_JOY_DOWN  38
#endif
#ifndef PIN_OFFSET_JOY_LEFT
#define PIN_OFFSET_JOY_LEFT  140
#endif
#ifndef PIN_OFFSET_JOY_RIGHT
#define PIN_OFFSET_JOY_RIGHT 100
#endif
#ifndef PIN_OFFSET_JOY_PRESS
#define PIN_OFFSET_JOY_PRESS 99
#endif
#ifndef PIN_OFFSET_KEY1
#define PIN_OFFSET_KEY1      39
#endif
#ifndef PIN_OFFSET_KEY2
#define PIN_OFFSET_KEY2      40
#endif
#ifndef PIN_OFFSET_KEY3
#define PIN_OFFSET_KEY3      98
#endif

#endif /* LCD_HAT_CONFIG_H */
