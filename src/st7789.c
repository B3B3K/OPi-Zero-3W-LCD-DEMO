#define _GNU_SOURCE
#include "st7789.h"
#include <fcntl.h>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef GPIOHANDLE_REQUEST_BIAS_PULL_UP
#define GPIOHANDLE_REQUEST_BIAS_PULL_UP (1UL << 5)
#endif

enum {
    IN_UP = 0, IN_DOWN = 1, IN_LEFT = 2, IN_RIGHT = 3,
    IN_PRESS = 4, IN_KEY1 = 5, IN_KEY2 = 6, IN_KEY3 = 7, IN_COUNT = 8
};

static int g_fd_rst = -1;
static int g_fd_dc = -1;
static int g_fd_bl = -1;
static int g_fd_inputs = -1;
static int g_spi_fd = -1;
static uint16_t g_x_off = 0;
static uint16_t g_y_off = 0;

static int request_output_line(const char *chip_dev, uint32_t offset, uint8_t init_val, const char *label) {
    int cfd = open(chip_dev, O_RDONLY);
    if (cfd < 0) return -1;
    struct gpiohandle_request req;
    memset(&req, 0, sizeof(req));
    req.lineoffsets[0] = offset;
    req.flags = GPIOHANDLE_REQUEST_OUTPUT;
    req.default_values[0] = init_val;
    req.lines = 1;
    strncpy(req.consumer_label, label, sizeof(req.consumer_label) - 1);
    if (ioctl(cfd, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0) {
        close(cfd);
        return -1;
    }
    close(cfd);
    return req.fd;
}

static void gpio_set(int line_fd, uint8_t val) {
    if (line_fd < 0) return;
    struct gpiohandle_data d;
    d.values[0] = val;
    ioctl(line_fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &d);
}

int hat_gpio_init(void) {
    /* Optional wiringOP pull-up assist on Allwinner pinctrl if /usr/bin/gpio is installed */
    if (access("/usr/bin/gpio", X_OK) == 0) {
        const int phys_pins[8] = {31, 35, 29, 37, 33, 40, 38, 36};
        char cmd[256];
        for (int i = 0; i < 8; i++) {
            snprintf(cmd, sizeof(cmd),
                     "/usr/bin/gpio -1 mode %d in >/dev/null 2>&1; /usr/bin/gpio -1 mode %d up >/dev/null 2>&1",
                     phys_pins[i], phys_pins[i]);
            int rc = system(cmd);
            (void)rc;
        }
    }

    g_fd_rst = request_output_line(GPIO_CHIP_MAIN, PIN_OFFSET_RST, 1, "st7789-rst");
    g_fd_dc  = request_output_line(GPIO_CHIP_MAIN, PIN_OFFSET_DC,  1, "st7789-dc");
    g_fd_bl  = request_output_line(GPIO_CHIP_BL,   PIN_OFFSET_BL,  1, "st7789-bl");
    if (g_fd_rst < 0 || g_fd_dc < 0) {
        fprintf(stderr, "Failed to claim ST7789 RST/DC GPIO lines on %s\n", GPIO_CHIP_MAIN);
        return -1;
    }

    int cfd = open(GPIO_CHIP_MAIN, O_RDONLY);
    if (cfd < 0) {
        perror("open gpiochip");
        return -1;
    }
    struct gpiohandle_request req;
    memset(&req, 0, sizeof(req));
    req.lineoffsets[IN_UP]    = PIN_OFFSET_JOY_UP;
    req.lineoffsets[IN_DOWN]  = PIN_OFFSET_JOY_DOWN;
    req.lineoffsets[IN_LEFT]  = PIN_OFFSET_JOY_LEFT;
    req.lineoffsets[IN_RIGHT] = PIN_OFFSET_JOY_RIGHT;
    req.lineoffsets[IN_PRESS] = PIN_OFFSET_JOY_PRESS;
    req.lineoffsets[IN_KEY1]  = PIN_OFFSET_KEY1;
    req.lineoffsets[IN_KEY2]  = PIN_OFFSET_KEY2;
    req.lineoffsets[IN_KEY3]  = PIN_OFFSET_KEY3;
    req.lines = IN_COUNT;
    req.flags = GPIOHANDLE_REQUEST_INPUT | GPIOHANDLE_REQUEST_BIAS_PULL_UP;
    strncpy(req.consumer_label, "lcd-hat-input", sizeof(req.consumer_label) - 1);
    if (ioctl(cfd, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0) {
        req.flags = GPIOHANDLE_REQUEST_INPUT;
        if (ioctl(cfd, GPIO_GET_LINEHANDLE_IOCTL, &req) < 0) {
            perror("GPIO_GET_LINEHANDLE_IOCTL inputs");
            close(cfd);
            return -1;
        }
    }
    close(cfd);
    g_fd_inputs = req.fd;
    return 0;
}

int hat_gpio_read(HatInputState *out, int rotation) {
    struct gpiohandle_data gd;
    if (ioctl(g_fd_inputs, GPIOHANDLE_GET_LINE_VALUES_IOCTL, &gd) < 0) {
        return -1;
    }
    int raw_up    = (gd.values[IN_UP] == 0);
    int raw_down  = (gd.values[IN_DOWN] == 0);
    int raw_left  = (gd.values[IN_LEFT] == 0);
    int raw_right = (gd.values[IN_RIGHT] == 0);

    out->up = raw_up;
    out->down = raw_down;
    out->left = raw_left;
    out->right = raw_right;
    if (rotation == 90) {
        out->up = raw_left; out->down = raw_right; out->left = raw_down; out->right = raw_up;
    } else if (rotation == 180) {
        out->up = raw_down; out->down = raw_up; out->left = raw_right; out->right = raw_left;
    } else if (rotation == 270) {
        out->up = raw_right; out->down = raw_left; out->left = raw_up; out->right = raw_down;
    }

    out->press = (gd.values[IN_PRESS] == 0);
    out->key1  = (gd.values[IN_KEY1] == 0);
    out->key2  = (gd.values[IN_KEY2] == 0);
    out->key3  = (gd.values[IN_KEY3] == 0);
    return 0;
}

static void spi_write_bytes(const uint8_t *buf, size_t len) {
    const size_t chunk = 4096;
    size_t off = 0;
    while (off < len) {
        size_t n = (len - off > chunk) ? chunk : (len - off);
        ssize_t w = write(g_spi_fd, buf + off, n);
        if (w < 0) return;
        off += (size_t)w;
    }
}

static void lcd_cmd(uint8_t cmd) { gpio_set(g_fd_dc, 0); spi_write_bytes(&cmd, 1); }
static void lcd_data8(uint8_t d) { gpio_set(g_fd_dc, 1); spi_write_bytes(&d, 1); }
static void lcd_data_buf(const uint8_t *buf, size_t len) { gpio_set(g_fd_dc, 1); spi_write_bytes(buf, len); }

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    uint16_t xs = x0 + g_x_off, xe = x1 + g_x_off;
    uint16_t ys = y0 + g_y_off, ye = y1 + g_y_off;
    uint8_t ca[4] = {(uint8_t)(xs >> 8), (uint8_t)(xs & 0xFF), (uint8_t)(xe >> 8), (uint8_t)(xe & 0xFF)};
    uint8_t ra[4] = {(uint8_t)(ys >> 8), (uint8_t)(ys & 0xFF), (uint8_t)(ye >> 8), (uint8_t)(ye & 0xFF)};
    lcd_cmd(0x2A); lcd_data_buf(ca, 4);
    lcd_cmd(0x2B); lcd_data_buf(ra, 4);
    lcd_cmd(0x2C);
}

int hat_st7789_init(const char *spidev_path, uint32_t speed_hz, int rotation) {
    g_spi_fd = open(spidev_path, O_RDWR);
    if (g_spi_fd < 0) {
        perror("open spidev");
        return -1;
    }
    uint8_t mode = SPI_MODE_0, bits = 8;
    ioctl(g_spi_fd, SPI_IOC_WR_MODE, &mode);
    ioctl(g_spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits);
    ioctl(g_spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &speed_hz);

    gpio_set(g_fd_bl, 1);
    gpio_set(g_fd_rst, 1); usleep(50000);
    gpio_set(g_fd_rst, 0); usleep(50000);
    gpio_set(g_fd_rst, 1); usleep(120000);

    uint8_t madctl = 0x70;
    g_x_off = 0;
    g_y_off = 0;
    if (rotation == 90) madctl = 0x00;
    else if (rotation == 180) { madctl = 0xA0; g_x_off = 80; }
    else if (rotation == 270) { madctl = 0xC0; g_y_off = 80; }

    lcd_cmd(0x36); lcd_data8(madctl);
    lcd_cmd(0x3A); lcd_data8(0x05);
    lcd_cmd(0xB2); lcd_data8(0x0C); lcd_data8(0x0C); lcd_data8(0x00); lcd_data8(0x33); lcd_data8(0x33);
    lcd_cmd(0xB7); lcd_data8(0x35);
    lcd_cmd(0xBB); lcd_data8(0x19);
    lcd_cmd(0xC0); lcd_data8(0x2C);
    lcd_cmd(0xC2); lcd_data8(0x01);
    lcd_cmd(0xC3); lcd_data8(0x12);
    lcd_cmd(0xC4); lcd_data8(0x20);
    lcd_cmd(0xC6); lcd_data8(0x0F);
    lcd_cmd(0xD0); lcd_data8(0xA4); lcd_data8(0xA1);

    lcd_cmd(0xE0);
    const uint8_t pvg[14] = {0xD0,0x04,0x0D,0x11,0x13,0x2B,0x3F,0x54,0x4C,0x18,0x0D,0x0B,0x1F,0x23};
    lcd_data_buf(pvg, 14);

    lcd_cmd(0xE1);
    const uint8_t nvg[14] = {0xD0,0x04,0x0C,0x11,0x13,0x2C,0x3F,0x44,0x51,0x2F,0x1F,0x1F,0x20,0x23};
    lcd_data_buf(nvg, 14);

    lcd_cmd(0x21);
    lcd_cmd(0x11); usleep(120000);
    lcd_cmd(0x29); usleep(20000);
    return 0;
}

void hat_st7789_present_delta(const uint16_t *fb_cur, uint16_t *fb_prev, int force_full) {
    int y_min = LCD_H, y_max = -1;
    if (force_full) {
        y_min = 0;
        y_max = LCD_H - 1;
    } else {
        for (int y = 0; y < LCD_H; y++) {
            if (memcmp(&fb_cur[y * LCD_W], &fb_prev[y * LCD_W], LCD_W * sizeof(uint16_t)) != 0) {
                if (y < y_min) y_min = y;
                y_max = y;
            }
        }
    }
    if (y_max >= y_min) {
        size_t rows = (size_t)(y_max - y_min + 1);
        lcd_set_window(0, (uint16_t)y_min, LCD_W - 1, (uint16_t)y_max);
        lcd_data_buf((const uint8_t *)&fb_cur[y_min * LCD_W], rows * LCD_W * sizeof(uint16_t));
        memcpy(&fb_prev[y_min * LCD_W], &fb_cur[y_min * LCD_W], rows * LCD_W * sizeof(uint16_t));
    }
}

void hat_hardware_close(void) {
    if (g_spi_fd >= 0) { close(g_spi_fd); g_spi_fd = -1; }
    if (g_fd_inputs >= 0) { close(g_fd_inputs); g_fd_inputs = -1; }
    if (g_fd_rst >= 0) { close(g_fd_rst); g_fd_rst = -1; }
    if (g_fd_dc >= 0)  { close(g_fd_dc);  g_fd_dc = -1; }
    if (g_fd_bl >= 0)  { close(g_fd_bl);  g_fd_bl = -1; }
}
