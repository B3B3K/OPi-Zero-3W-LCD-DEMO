#ifndef LCD_HAT_ST7789_H
#define LCD_HAT_ST7789_H

#include <stdint.h>
#include "config.h"

typedef struct {
    int up;
    int down;
    int left;
    int right;
    int press;
    int key1;
    int key2;
    int key3;
} HatInputState;

int hat_gpio_init(void);
int hat_gpio_read(HatInputState *out, int rotation);
int hat_st7789_init(const char *spidev_path, uint32_t speed_hz, int rotation);
void hat_st7789_present_delta(const uint16_t *fb_cur, uint16_t *fb_prev, int force_full);
void hat_hardware_close(void);

#endif /* LCD_HAT_ST7789_H */
