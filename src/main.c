#define _GNU_SOURCE
#include "config.h"
#include "emu_libretro.h"
#include "font5x7.h"
#include "st7789.h"
#include "vt100.h"
#include "x11_mirror.h"
#include <dirent.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum {
    MODE_TTY = 0,
    MODE_UI  = 1
};

static volatile sig_atomic_t g_running = 1;
static volatile int g_mode = MODE_TTY;
static volatile int g_active_slot = 0; /* 0..2 = TTY1..3, 3 = GBC Menu */
static volatile int g_holding_left = 0;
static volatile int g_want_start_rom = 0;
static volatile int g_want_stop_rom = 0;

static int g_rotation = 0;
static char g_wifi_iface[64] = "wlan0";
static char g_udc_name[128] = "";
static char g_mode_file[256] = DEFAULT_MODE_FILE;
static volatile int g_stat_wifi = 0;
static volatile int g_stat_adb = 0;
static volatile int g_stat_bt = 0;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000ULL);
}

/* ---------------- Hardware Status Polling (Wi-Fi, ADB, Bluetooth) ---------------- */
static int check_wifi_connected(void) {
    char path[128];
    snprintf(path, sizeof(path), "/sys/class/net/%.63s/operstate", g_wifi_iface);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[32] = {0};
    int ok = (fgets(buf, sizeof(buf), f) != NULL && strncmp(buf, "up", 2) == 0);
    fclose(f);
    if (!ok) return 0;

    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) != 0) return ok;
    int has_ip = 0;
    for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
        if (p->ifa_name && strcmp(p->ifa_name, g_wifi_iface) == 0 &&
            p->ifa_addr && p->ifa_addr->sa_family == AF_INET) {
            has_ip = 1;
            break;
        }
    }
    freeifaddrs(ifa);
    return has_ip;
}

static int check_adb_connected(void) {
    if (access("/dev/usb-ffs/adb/ep1", F_OK) != 0) return 0;

    char state_path[320];
    if (g_udc_name[0] != '\0') {
        snprintf(state_path, sizeof(state_path), "/sys/class/udc/%.127s/state", g_udc_name);
        FILE *f = fopen(state_path, "r");
        if (!f) return 0;
        char buf[32] = {0};
        int ok = (fgets(buf, sizeof(buf), f) != NULL && strncmp(buf, "configured", 10) == 0);
        fclose(f);
        return ok;
    }

    /* Auto-discover first UDC in /sys/class/udc */
    DIR *d = opendir("/sys/class/udc");
    if (!d) return 0;
    int configured = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(state_path, sizeof(state_path), "/sys/class/udc/%.255s/state", de->d_name);
        FILE *f = fopen(state_path, "r");
        if (f) {
            char buf[32] = {0};
            if (fgets(buf, sizeof(buf), f) && strncmp(buf, "configured", 10) == 0) configured = 1;
            fclose(f);
        }
        if (configured) break;
    }
    closedir(d);
    return configured;
}

static int check_bt_connected(void) {
    DIR *d = opendir("/sys/class/bluetooth");
    if (!d) return 0;
    int connected = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "hci", 3) == 0 && strchr(de->d_name, ':') != NULL) {
            connected = 1;
            break;
        }
    }
    closedir(d);
    return connected;
}

static void write_mode_str(const char *s) {
    FILE *f = fopen(g_mode_file, "w");
    if (f) {
        fprintf(f, "%s\n", s);
        fclose(f);
        chmod(g_mode_file, 0666);
    }
}

static void poll_mode_and_status(void) {
    FILE *f = fopen(g_mode_file, "r");
    if (f) {
        char buf[32] = {0};
        if (fgets(buf, sizeof(buf), f)) {
            if (strncasecmp(buf, "UI", 2) == 0) {
                if (emu_is_playing()) g_want_stop_rom = 1;
                g_mode = MODE_UI;
            } else if (strncasecmp(buf, "GBC", 3) == 0 || strncasecmp(buf, "GBA", 3) == 0) {
                g_mode = MODE_TTY;
                g_active_slot = SLOT_GBC;
                write_mode_str("TTY");
            } else if (strncasecmp(buf, "TTY", 3) == 0) {
                if (g_mode == MODE_UI) {
                    g_mode = MODE_TTY;
                    if (g_active_slot == SLOT_GBC) g_active_slot = 0;
                }
            }
        }
        fclose(f);
    }
    g_stat_wifi = check_wifi_connected();
    g_stat_adb  = check_adb_connected();
    g_stat_bt   = check_bt_connected();
}

static void draw_notification_bar(uint16_t *fb, int slot) {
    const uint16_t bar_bg      = rgb565_be(20, 25, 36);
    const uint16_t bar_border  = rgb565_be(46, 56, 78);
    const uint16_t col_green   = rgb565_be(36, 224, 102);
    const uint16_t col_green_d = rgb565_be(20, 120, 58);
    const uint16_t col_silver  = rgb565_be(158, 167, 182);
    const uint16_t col_silv_d  = rgb565_be(85, 92, 105);
    const uint16_t col_amber   = rgb565_be(255, 175, 55);

    fill_rect(fb, 0, 0, LCD_W, BAR_H - 1, bar_bg);
    fill_rect(fb, 0, BAR_H - 1, LCD_W, 1, bar_border);

    for (int i = 0; i < MAX_TTYS; i++) {
        int cx = 13 + i * 15;
        if (i == slot) draw_dot(fb, cx, 9, col_green, col_green_d);
        else           draw_dot(fb, cx, 9, col_silver, col_silv_d);
    }

    if (slot == SLOT_GBC) {
        fill_rect(fb, 56, 3, 26, 13, col_green_d);
        draw_text_small(fb, 60, 6, "GBC", col_green, col_green_d);
    } else {
        char lbl[16];
        snprintf(lbl, sizeof(lbl), "TTY%d", slot + 1);
        draw_text_small(fb, 58, 6, lbl, col_silver, bar_bg);
        int is_htop = 0;
        if (vt100_get_fg_program(slot, &is_htop) > 0) {
            draw_text_small(fb, 90, 6, is_htop ? "K3:KILL" : "RUNNING", col_amber, bar_bg);
        }
    }

    draw_icon12(fb, 180, 4, ICON_WIFI, g_stat_wifi ? col_green : col_silver);
    draw_icon12(fb, 200, 4, ICON_ADB,  g_stat_adb  ? col_green : col_silver);
    draw_icon12(fb, 220, 4, ICON_BT,   g_stat_bt   ? col_green : col_silver);
}

/* ---------------- Background Threads ---------------- */
static void *pty_thread_fn(void *arg) {
    (void)arg;
    while (g_running) {
        vt100_poll_ptys();
    }
    return NULL;
}

enum { BTN_IDLE = 0, BTN_FIRST_DOWN = 1, BTN_HOLDING_LEFT = 2, BTN_WAIT_SECOND = 3, BTN_SECOND_DOWN = 4 };

static void *input_thread_fn(void *arg) {
    (void)arg;
    int prev_k1 = 0, prev_k2 = 0, prev_k3 = 0;
    uint64_t k1_ms = 0, k2_ms = 0, k3_ms = 0;

    int prev_dir = -1;
    uint64_t dir_next_rep_ms = 0;
    int tty_prev_press = 0;
    uint64_t tty_press_ms = 0;

    int emu_prev_press = 0, emu_tap_count = 0, emu_ignore_press = 0;
    uint64_t emu_first_rel_ms = 0, emu_press_edge_ms = 0, emu_k1_down_ms = 0;

    int alt_held = 0;
    uint64_t alt_deadline = 0;
    int press_state = BTN_IDLE, ui_prev_press = 0;
    uint64_t press_chg_ms = 0, t_press_down = 0, t_first_up = 0, move_start_ms = 0;
    float rem_x = 0.0f, rem_y = 0.0f;

    while (g_running) {
        HatInputState in;
        if (hat_gpio_read(&in, g_rotation) < 0) {
            usleep(10000);
            continue;
        }
        uint64_t now = now_ms();

        /* 1. IN-GAME GBC / GBA CONTROLS */
        if (g_mode == MODE_TTY && g_active_slot == SLOT_GBC && emu_is_playing()) {
            emu_set_button(RETRO_DEVICE_ID_JOYPAD_UP,    (int16_t)in.up);
            emu_set_button(RETRO_DEVICE_ID_JOYPAD_DOWN,  (int16_t)in.down);
            emu_set_button(RETRO_DEVICE_ID_JOYPAD_LEFT,  (int16_t)in.left);
            emu_set_button(RETRO_DEVICE_ID_JOYPAD_RIGHT, (int16_t)in.right);
            emu_set_button(RETRO_DEVICE_ID_JOYPAD_A,     (int16_t)in.key2);
            emu_set_button(RETRO_DEVICE_ID_JOYPAD_B,     (int16_t)in.key3);

            if (emu_ignore_press) {
                if (!in.press) { emu_ignore_press = 0; emu_prev_press = 0; }
            } else {
                if (in.press != emu_prev_press && (now - emu_press_edge_ms) >= 18) {
                    emu_prev_press = in.press;
                    emu_press_edge_ms = now;
                    if (!in.press) {
                        emu_tap_count++;
                        if (emu_tap_count == 1) emu_first_rel_ms = now;
                        else if (emu_tap_count >= 2) { emu_pulse_select(6); emu_tap_count = 0; }
                    }
                }
                if (emu_tap_count == 1 && !emu_prev_press && (now - emu_first_rel_ms) >= 230) {
                    emu_pulse_start(6);
                    emu_tap_count = 0;
                }
            }

            if (in.key1) {
                if (emu_k1_down_ms == 0) emu_k1_down_ms = now;
                uint64_t held = now - emu_k1_down_ms;
                if (held >= 400) {
                    int pct = (int)((held - 400) * 100ULL / 1100ULL);
                    emu_set_exit_hold_pct(pct > 100 ? 100 : pct);
                }
                if (held >= 1500) {
                    emu_set_exit_hold_pct(0);
                    emu_k1_down_ms = 0;
                    g_want_stop_rom = 1;
                }
            } else {
                emu_k1_down_ms = 0;
                emu_set_exit_hold_pct(0);
            }

            prev_k1 = in.key1; prev_k2 = in.key2; prev_k3 = in.key3;
            tty_prev_press = in.press;
            usleep(5000);
            continue;
        }

        /* 2. GBC GAME MENU CONTROLS */
        if (g_mode == MODE_TTY && g_active_slot == SLOT_GBC) {
            int dir = in.up ? -1 : (in.down ? 1 : 0);
            if (dir != 0) {
                if (dir != prev_dir || now >= dir_next_rep_ms) {
                    emu_menu_move(dir);
                    dir_next_rep_ms = (dir != prev_dir) ? (now + 280) : (now + 90);
                    prev_dir = dir;
                }
            } else {
                prev_dir = 0;
            }

            if (in.press && !tty_prev_press && (now - tty_press_ms) >= 150) {
                tty_press_ms = now;
                if (emu_rom_count() > 0) {
                    emu_tap_count = 0;
                    emu_ignore_press = 1;
                    g_want_start_rom = 1;
                }
            }
            tty_prev_press = in.press;

            if (in.key1 && !prev_k1 && (now - k1_ms) >= 150) { k1_ms = now; g_active_slot = (g_active_slot + 1) % TOTAL_SLOTS; }
            if (in.key2 && !prev_k2 && (now - k2_ms) >= 150) { k2_ms = now; g_active_slot = (g_active_slot + TOTAL_SLOTS - 1) % TOTAL_SLOTS; }

            prev_k1 = in.key1; prev_k2 = in.key2; prev_k3 = in.key3;
            usleep(5000);
            continue;
        }

        /* 3. 3-TTY TERMINAL CONTROLS */
        if (g_mode == MODE_TTY) {
            int sel = g_active_slot;
            if (sel < 0 || sel >= MAX_TTYS) sel = 0;

            int dir = -1;
            if (in.up) dir = 0;
            else if (in.down) dir = 1;
            else if (in.right) dir = 2;
            else if (in.left) dir = 3;

            if (dir != -1) {
                if (dir != prev_dir || now >= dir_next_rep_ms) {
                    vt100_send_arrow(sel, dir);
                    dir_next_rep_ms = (dir != prev_dir) ? (now + 300) : (now + 55);
                    prev_dir = dir;
                }
            } else {
                prev_dir = -1;
            }

            if (in.press && !tty_prev_press && (now - tty_press_ms) >= 40) {
                tty_press_ms = now;
                vt100_send_key(sel, "\r");
            }
            tty_prev_press = in.press;

            if (in.key1 && !prev_k1 && (now - k1_ms) >= 120) { k1_ms = now; g_active_slot = (g_active_slot + 1) % TOTAL_SLOTS; }
            if (in.key2 && !prev_k2 && (now - k2_ms) >= 120) { k2_ms = now; g_active_slot = (g_active_slot + TOTAL_SLOTS - 1) % TOTAL_SLOTS; }
            if (in.key3 && !prev_k3 && (now - k3_ms) >= 180) { k3_ms = now; vt100_toggle_htop_or_kill(sel); }

            prev_k1 = in.key1; prev_k2 = in.key2; prev_k3 = in.key3;
            usleep(5000);
            continue;
        }

        /* 4. UI DESKTOP MOUSE & HOTKEY CONTROLS */
        int dx_dir = in.right - in.left, dy_dir = in.down - in.up;
        int moving = (dx_dir != 0 || dy_dir != 0);
        if (moving) {
            if (move_start_ms == 0) move_start_ms = now;
            uint64_t held_ms = now - move_start_ms;
            float spd;
            if (held_ms < 140) spd = 95.0f;
            else if (held_ms < 650) spd = 95.0f + ((float)(held_ms - 140) / 510.0f) * 340.0f;
            else {
                float t = (float)(held_ms - 650) / 700.0f;
                if (t > 1.0f) t = 1.0f;
                spd = 435.0f + t * 440.0f;
            }
            float step = spd * 0.005f * ((dx_dir && dy_dir) ? 0.70710678f : 1.0f);
            rem_x += (float)dx_dir * step;
            rem_y += (float)dy_dir * step;
            int ix = (int)rem_x, iy = (int)rem_y;
            if (ix || iy) {
                rem_x -= (float)ix;
                rem_y -= (float)iy;
                x11_input_move(ix, iy);
            }
        } else {
            move_start_ms = 0;
            rem_x = 0.0f;
            rem_y = 0.0f;
        }

        if (in.press != ui_prev_press && (now - press_chg_ms) >= 18) {
            ui_prev_press = in.press;
            press_chg_ms = now;
            if (in.press) {
                if (press_state == BTN_IDLE) { t_press_down = now; press_state = BTN_FIRST_DOWN; }
                else if (press_state == BTN_WAIT_SECOND) { t_press_down = now; press_state = BTN_SECOND_DOWN; }
            } else {
                if (press_state == BTN_FIRST_DOWN) { t_first_up = now; press_state = BTN_WAIT_SECOND; }
                else if (press_state == BTN_HOLDING_LEFT) {
                    x11_input_button(1, 0);
                    g_holding_left = 0;
                    press_state = BTN_IDLE;
                } else if (press_state == BTN_SECOND_DOWN) {
                    x11_input_click(3);
                    press_state = BTN_IDLE;
                }
            }
        }
        if (press_state == BTN_FIRST_DOWN && ui_prev_press) {
            if ((now - t_press_down) >= (uint64_t)(moving ? 130 : 260)) {
                x11_input_button(1, 1);
                g_holding_left = 1;
                press_state = BTN_HOLDING_LEFT;
            }
        } else if (press_state == BTN_WAIT_SECOND && (now - t_first_up) >= 260) {
            x11_input_click(1);
            press_state = BTN_IDLE;
        } else if (press_state == BTN_SECOND_DOWN && ui_prev_press && (now - t_press_down) >= 320) {
            x11_input_button(1, 1);
            g_holding_left = 1;
            press_state = BTN_HOLDING_LEFT;
        }

        if (in.key1 && !prev_k1 && (now - k1_ms) >= 40) { k1_ms = now; x11_input_ctrl_c(); }
        if (in.key2 && !prev_k2 && (now - k2_ms) >= 40) { k2_ms = now; x11_input_ctrl_v(); }
        if (in.key3 && !prev_k3 && (now - k3_ms) >= 40) {
            k3_ms = now;
            x11_input_alt_tab_step(&alt_held);
            alt_deadline = now + 650;
        }
        if (alt_held && !in.key3 && now >= alt_deadline) {
            x11_input_alt_release(&alt_held);
        }

        prev_k1 = in.key1; prev_k2 = in.key2; prev_k3 = in.key3;
        usleep(5000);
    }

    x11_input_alt_release(&alt_held);
    return NULL;
}

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    const char *env_user = getenv("LCD_USER");
    if (!env_user || !env_user[0]) env_user = "orangepi";

    uid_t user_uid = 1000;
    gid_t user_gid = 1000;
    char default_rom_dir[256];
    struct passwd *pw = getpwnam(env_user);
    if (pw) {
        user_uid = pw->pw_uid;
        user_gid = pw->pw_gid;
        snprintf(default_rom_dir, sizeof(default_rom_dir), "%.240s/gba", pw->pw_dir);
    } else {
        snprintf(default_rom_dir, sizeof(default_rom_dir), "/home/orangepi/gba");
    }

    const char *env_rom_dir = getenv("LCD_ROM_DIR");
    if (!env_rom_dir || !env_rom_dir[0]) env_rom_dir = default_rom_dir;

    const char *env_spi_dev = getenv("LCD_SPI_DEV");
    if (!env_spi_dev || !env_spi_dev[0]) env_spi_dev = "/dev/spidev3.0";

    uint32_t spi_hz = 24000000;
    const char *env_hz = getenv("LCD_SPI_HZ");
    if (env_hz && atoi(env_hz) > 1000000) spi_hz = (uint32_t)atoi(env_hz);

    const char *env_rot = getenv("LCD_ROTATE");
    if (env_rot) g_rotation = atoi(env_rot);

    const char *env_wifi = getenv("LCD_WIFI_IFACE");
    if (env_wifi && env_wifi[0]) snprintf(g_wifi_iface, sizeof(g_wifi_iface), "%s", env_wifi);

    const char *env_udc = getenv("LCD_UDC_NAME");
    if (env_udc && env_udc[0]) snprintf(g_udc_name, sizeof(g_udc_name), "%s", env_udc);

    const char *env_mfile = getenv("LCD_MODE_FILE");
    if (env_mfile && env_mfile[0]) snprintf(g_mode_file, sizeof(g_mode_file), "%s", env_mfile);

    x11_mirror_init();
    if (hat_gpio_init() < 0) return 1;
    if (hat_st7789_init(env_spi_dev, spi_hz, g_rotation) < 0) return 1;

    vt100_init(env_user);
    emu_init(env_rom_dir, user_uid, user_gid);
    write_mode_str("TTY");
    poll_mode_and_status();

    pthread_t pty_tid, in_tid;
    if (pthread_create(&pty_tid, NULL, pty_thread_fn, NULL) != 0) return 1;
    if (pthread_create(&in_tid, NULL, input_thread_fn, NULL) != 0) return 1;

    uint16_t fb_cur[LCD_W * LCD_H];
    uint16_t fb_prev[LCD_W * LCD_H];
    memset(fb_prev, 0xFF, sizeof(fb_prev));

    uint32_t frame_idx = 0;
    uint64_t last_status_ms = 0, last_scan_ms = 0, last_sram_ms = 0, next_emu_us = 0;

    while (g_running) {
        uint64_t t_ms = now_ms();
        if (t_ms - last_status_ms >= 350) {
            last_status_ms = t_ms;
            poll_mode_and_status();
        }
        if (g_want_stop_rom) {
            g_want_stop_rom = 0;
            emu_stop_game();
        }
        if (g_want_start_rom) {
            g_want_start_rom = 0;
            emu_start_selected();
            next_emu_us = now_us();
            last_sram_ms = t_ms;
        }

        if (g_mode == MODE_TTY && g_active_slot == SLOT_GBC && emu_is_playing()) {
            emu_step_frame(fb_cur);
            if (t_ms - last_sram_ms >= 4000) {
                last_sram_ms = t_ms;
                emu_flush_sram(0);
            }
        } else if (g_mode == MODE_TTY && g_active_slot == SLOT_GBC) {
            if (t_ms - last_scan_ms >= 1500) {
                last_scan_ms = t_ms;
                emu_refresh_roms();
            }
            draw_notification_bar(fb_cur, SLOT_GBC);
            emu_render_menu(fb_cur);
        } else if (g_mode == MODE_TTY) {
            int sel = g_active_slot;
            if (sel < 0 || sel >= MAX_TTYS) sel = 0;
            draw_notification_bar(fb_cur, sel);
            vt100_render_cells(sel, fb_cur, frame_idx);
        } else {
            if (x11_mirror_render(fb_cur, g_holding_left) < 0) {
                memset(fb_cur, 0, sizeof(fb_cur));
                draw_text_small(fb_cur, 36, 110, "Waiting for X11 display...", rgb565_be(200, 200, 210), 0);
            }
        }

        hat_st7789_present_delta(fb_cur, fb_prev, (frame_idx % 120U) == 0);
        frame_idx++;

        if (g_mode == MODE_TTY && g_active_slot == SLOT_GBC && emu_is_playing()) {
            next_emu_us += 16667ULL;
            uint64_t cur_us = now_us();
            if (next_emu_us > cur_us) usleep((useconds_t)(next_emu_us - cur_us));
            else if (cur_us - next_emu_us > 100000ULL) next_emu_us = cur_us;
        } else {
            usleep(22000);
        }
    }

    emu_stop_game();
    pthread_join(in_tid, NULL);
    pthread_join(pty_tid, NULL);
    vt100_shutdown();
    x11_mirror_shutdown();
    hat_hardware_close();
    return 0;
}
