#define _GNU_SOURCE
#include "emu_libretro.h"
#include "config.h"
#include "font5x7.h"
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define RETRO_DEVICE_JOYPAD 1
#define RETRO_MEMORY_SAVE_RAM 0
#define RETRO_PIXEL_FORMAT_0RGB1555 0
#define RETRO_PIXEL_FORMAT_XRGB8888 1
#define RETRO_PIXEL_FORMAT_RGB565   2

#define RETRO_ENVIRONMENT_GET_OVERSCAN         2
#define RETRO_ENVIRONMENT_GET_CAN_DUPE         3
#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY 9
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT     10
#define RETRO_ENVIRONMENT_GET_VARIABLE         15
#define RETRO_ENVIRONMENT_SET_VARIABLES        16
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE  17
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE    27
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY   31

struct retro_variable {
    const char *key;
    const char *value;
};

struct retro_game_info {
    const char *path;
    const void *data;
    size_t size;
    const char *meta;
};

struct retro_log_callback {
    void (*log)(int level, const char *fmt, ...);
};

typedef bool (*retro_environment_t)(unsigned cmd, void *data);
typedef void (*retro_video_refresh_t)(const void *data, unsigned width, unsigned height, size_t pitch);
typedef void (*retro_audio_sample_t)(int16_t left, int16_t right);
typedef size_t (*retro_audio_sample_batch_t)(const int16_t *data, size_t frames);
typedef void (*retro_input_poll_t)(void);
typedef int16_t (*retro_input_state_t)(unsigned port, unsigned device, unsigned index, unsigned id);

typedef struct {
    void *handle;
    void (*retro_init)(void);
    void (*retro_deinit)(void);
    void (*retro_set_environment)(retro_environment_t);
    void (*retro_set_video_refresh)(retro_video_refresh_t);
    void (*retro_set_audio_sample)(retro_audio_sample_t);
    void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*retro_set_input_poll)(retro_input_poll_t);
    void (*retro_set_input_state)(retro_input_state_t);
    bool (*retro_load_game)(const struct retro_game_info *);
    void (*retro_unload_game)(void);
    void (*retro_run)(void);
    void *(*retro_get_memory_data)(unsigned id);
    size_t (*retro_get_memory_size)(unsigned id);
} RetroCore;

#define MAX_ROMS 128
typedef struct {
    char display_name[256];
    char full_path[512];
} RomEntry;

static char g_rom_dir[256] = "/home/orangepi/gba";
static char g_save_dir[300] = "/home/orangepi/gba/saves";
static uid_t g_owner_uid = 1000;
static gid_t g_owner_gid = 1000;

static RomEntry g_roms[MAX_ROMS];
static int g_rom_count = 0;
static int g_rom_sel = 0;
static int g_rom_scroll = 0;
static char g_status_msg[64] = "";

static volatile int g_playing = 0;
static volatile int g_hold_pct = 0;
static volatile int16_t g_btns[16];
static volatile int g_pulse_start = 0;
static volatile int g_pulse_select = 0;

static RetroCore g_core;
static int g_pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
static uint16_t g_emu_fb[LCD_W * LCD_H];
static uint8_t *g_rom_buf = NULL;
static char g_save_path[512] = "";
static uint8_t *g_sram_shadow = NULL;
static size_t g_sram_size = 0;
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;

static void retro_log_stub(int level, const char *fmt, ...) {
    (void)level;
    (void)fmt;
}

static bool cb_env(unsigned cmd, void *data) {
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_OVERSCAN:
            if (data) *(bool *)data = false;
            return true;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            if (data) *(bool *)data = true;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            if (data) {
                int fmt = *(const int *)data;
                if (fmt >= 0 && fmt <= 2) { g_pixfmt = fmt; return true; }
            }
            return false;
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            if (data) *(const char **)data = g_save_dir;
            return true;
        case RETRO_ENVIRONMENT_SET_VARIABLES:
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            if (data) *(bool *)data = false;
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE:
            if (data) {
                struct retro_variable *v = (struct retro_variable *)data;
                v->value = NULL;
                if (v->key) {
                    if (strcmp(v->key, "gambatte_gb_colorization") == 0) { v->value = "internal"; return true; }
                    if (strcmp(v->key, "gambatte_gb_internal_palette") == 0) { v->value = "GBC - Blue"; return true; }
                }
            }
            return false;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            if (data) ((struct retro_log_callback *)data)->log = retro_log_stub;
            return true;
        default:
            return false;
    }
}

static inline void unpack_px(const uint8_t *row, unsigned x, int fmt, uint32_t *r, uint32_t *g, uint32_t *b) {
    if (fmt == RETRO_PIXEL_FORMAT_RGB565) {
        uint16_t p = ((const uint16_t *)row)[x];
        *r = ((p >> 11) & 0x1FU) * 255U / 31U;
        *g = ((p >> 5)  & 0x3FU) * 255U / 63U;
        *b = (p         & 0x1FU) * 255U / 31U;
    } else if (fmt == RETRO_PIXEL_FORMAT_XRGB8888) {
        uint32_t p = ((const uint32_t *)row)[x];
        *r = (p >> 16) & 0xFFU;
        *g = (p >> 8)  & 0xFFU;
        *b = p         & 0xFFU;
    } else {
        uint16_t p = ((const uint16_t *)row)[x];
        *r = ((p >> 10) & 0x1FU) * 255U / 31U;
        *g = ((p >> 5)  & 0x1FU) * 255U / 31U;
        *b = (p         & 0x1FU) * 255U / 31U;
    }
}

static void cb_video(const void *data, unsigned width, unsigned height, size_t pitch) {
    if (!data || width == 0 || height == 0) return;

    if (width == 160 && height == 144) {
        /* 1.5x (2->3) sharp sub-pixel bilinear scaling -> 240x216 centered at y=12..227 */
        const int y_off = 12;
        uint32_t rr[2][240], gg[2][240], bb[2][240];

        for (unsigned sy = 0; sy < 144; sy += 2) {
            for (int pair = 0; pair < 2; pair++) {
                const uint8_t *src = (const uint8_t *)data + (sy + (unsigned)pair) * pitch;
                int dx = 0;
                for (unsigned sx = 0; sx < 160; sx += 2) {
                    uint32_t r0, g0, b0, r1, g1, b1;
                    unpack_px(src, sx,     g_pixfmt, &r0, &g0, &b0);
                    unpack_px(src, sx + 1, g_pixfmt, &r1, &g1, &b1);
                    rr[pair][dx]     = r0;            gg[pair][dx]     = g0;            bb[pair][dx]     = b0;
                    rr[pair][dx + 1] = (r0 + r1) >> 1; gg[pair][dx + 1] = (g0 + g1) >> 1; bb[pair][dx + 1] = (b0 + b1) >> 1;
                    rr[pair][dx + 2] = r1;            gg[pair][dx + 2] = g1;            bb[pair][dx + 2] = b1;
                    dx += 3;
                }
            }
            int dy = y_off + (int)(sy / 2) * 3;
            uint16_t *o0 = &g_emu_fb[dy * LCD_W];
            uint16_t *o1 = &g_emu_fb[(dy + 1) * LCD_W];
            uint16_t *o2 = &g_emu_fb[(dy + 2) * LCD_W];
            for (int x = 0; x < 240; x++) {
                o0[x] = rgb565_be(rr[0][x], gg[0][x], bb[0][x]);
                o1[x] = rgb565_be((rr[0][x] + rr[1][x]) >> 1,
                                  (gg[0][x] + gg[1][x]) >> 1,
                                  (bb[0][x] + bb[1][x]) >> 1);
                o2[x] = rgb565_be(rr[1][x], gg[1][x], bb[1][x]);
            }
        }
    } else {
        unsigned dst_w = LCD_W;
        unsigned dst_h = (height * LCD_W) / width;
        if (dst_h > LCD_H) dst_h = LCD_H;
        int y_off = (int)(LCD_H - dst_h) / 2;
        for (unsigned dy = 0; dy < dst_h; dy++) {
            unsigned sy = (dy * height) / dst_h;
            const uint8_t *src = (const uint8_t *)data + sy * pitch;
            uint16_t *dst = &g_emu_fb[(y_off + (int)dy) * LCD_W];
            for (unsigned dx = 0; dx < dst_w; dx++) {
                unsigned sx = (dx * width) / dst_w;
                uint32_t r, g, b;
                unpack_px(src, sx, g_pixfmt, &r, &g, &b);
                dst[dx] = rgb565_be(r, g, b);
            }
        }
    }

    int pct = g_hold_pct;
    int bar_w = (pct * LCD_W) / 100;
    uint16_t bar_col = rgb565_be(255, 180, 40);
    for (int y = 0; y < 4; y++) {
        uint16_t *row = &g_emu_fb[y * LCD_W];
        for (int x = 0; x < LCD_W; x++) row[x] = (pct > 0 && x < bar_w) ? bar_col : 0;
    }
}

static void cb_audio(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t cb_audio_batch(const int16_t *d, size_t frames) { (void)d; return frames; }
static void cb_poll(void) {}

static int16_t cb_input(unsigned port, unsigned device, unsigned index, unsigned id) {
    (void)index;
    if (port != 0 || device != RETRO_DEVICE_JOYPAD || id >= 16) return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_START  && g_pulse_start  > 0) return 1;
    if (id == RETRO_DEVICE_ID_JOYPAD_SELECT && g_pulse_select > 0) return 1;
    return g_btns[id];
}

static int has_rom_ext(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return 0;
    return (strcasecmp(dot, ".zip") == 0 || strcasecmp(dot, ".gbc") == 0 ||
            strcasecmp(dot, ".gb")  == 0 || strcasecmp(dot, ".gba") == 0);
}

static int cmp_rom(const void *a, const void *b) {
    return strcasecmp(((const RomEntry *)a)->display_name, ((const RomEntry *)b)->display_name);
}

static void scan_dir_into_list(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_rom_count < MAX_ROMS) {
        if (de->d_name[0] == '.' || !has_rom_ext(de->d_name)) continue;
        int dup = 0;
        for (int i = 0; i < g_rom_count; i++) {
            if (strcasecmp(g_roms[i].display_name, de->d_name) == 0) { dup = 1; break; }
        }
        if (dup) continue;
        snprintf(g_roms[g_rom_count].display_name, sizeof(g_roms[0].display_name), "%s", de->d_name);
        snprintf(g_roms[g_rom_count].full_path, sizeof(g_roms[0].full_path), "%.250s/%.255s", dir_path, de->d_name);
        g_rom_count++;
    }
    closedir(d);
}

void emu_init(const char *rom_dir, uid_t owner_uid, gid_t owner_gid) {
    if (rom_dir && rom_dir[0]) {
        snprintf(g_rom_dir, sizeof(g_rom_dir), "%s", rom_dir);
    }
    snprintf(g_save_dir, sizeof(g_save_dir), "%s/saves", g_rom_dir);
    g_owner_uid = owner_uid;
    g_owner_gid = owner_gid;
    mkdir(g_rom_dir, 0755);
    mkdir(g_save_dir, 0755);
    if (chown(g_rom_dir, g_owner_uid, g_owner_gid) != 0) { }
    if (chown(g_save_dir, g_owner_uid, g_owner_gid) != 0) { }
    emu_refresh_roms();
}

void emu_refresh_roms(void) {
    pthread_mutex_lock(&g_mtx);
    g_rom_count = 0;
    scan_dir_into_list(g_rom_dir);
    if (g_rom_count > 1) {
        qsort(g_roms, (size_t)g_rom_count, sizeof(RomEntry), cmp_rom);
    }
    if (g_rom_sel >= g_rom_count) g_rom_sel = (g_rom_count > 0) ? (g_rom_count - 1) : 0;
    if (g_rom_sel < 0) g_rom_sel = 0;
    pthread_mutex_unlock(&g_mtx);
}

int emu_rom_count(void) { return g_rom_count; }
int emu_selected_index(void) { return g_rom_sel; }
int emu_is_playing(void) { return g_playing; }

void emu_menu_move(int delta) {
    pthread_mutex_lock(&g_mtx);
    if (g_rom_count > 0) {
        g_rom_sel = (g_rom_sel + delta + g_rom_count) % g_rom_count;
    }
    pthread_mutex_unlock(&g_mtx);
}

void emu_set_button(unsigned id, int16_t pressed) {
    if (id < 16) g_btns[id] = pressed;
}

void emu_pulse_start(int frames)  { g_pulse_start = frames; }
void emu_pulse_select(int frames) { g_pulse_select = frames; }
void emu_set_exit_hold_pct(int pct) { g_hold_pct = pct; }

void emu_flush_sram(int force) {
    if (!g_core.handle || !g_core.retro_get_memory_data || !g_core.retro_get_memory_size) return;
    if (g_save_path[0] == '\0') return;
    size_t sz = g_core.retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    void *ptr = g_core.retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    if (!ptr || sz == 0 || sz > (8 * 1024 * 1024)) return;

    if (!g_sram_shadow || g_sram_size != sz) {
        free(g_sram_shadow);
        g_sram_shadow = (uint8_t *)malloc(sz);
        g_sram_size = sz;
        if (g_sram_shadow) memcpy(g_sram_shadow, ptr, sz);
        if (!force) return;
    }
    if (force || memcmp(g_sram_shadow, ptr, sz) != 0) {
        if (g_sram_shadow) memcpy(g_sram_shadow, ptr, sz);
        FILE *f = fopen(g_save_path, "wb");
        if (f) {
            fwrite(ptr, 1, sz, f);
            fclose(f);
            if (chown(g_save_path, g_owner_uid, g_owner_gid) != 0) { }
        }
    }
}

void emu_stop_game(void) {
    pthread_mutex_lock(&g_mtx);
    if (g_core.handle) {
        emu_flush_sram(1);
        if (g_core.retro_unload_game) g_core.retro_unload_game();
        if (g_core.retro_deinit) g_core.retro_deinit();
        dlclose(g_core.handle);
        memset(&g_core, 0, sizeof(g_core));
    }
    free(g_rom_buf);     g_rom_buf = NULL;
    free(g_sram_shadow); g_sram_shadow = NULL;
    g_sram_size = 0;
    g_save_path[0] = '\0';
    g_playing = 0;
    g_hold_pct = 0;
    pthread_mutex_unlock(&g_mtx);
}

static void clean_dir(const char *dir) {
    mkdir(dir, 0755);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char p[512];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        snprintf(p, sizeof(p), "%.240s/%.255s", dir, de->d_name);
        unlink(p);
    }
    closedir(d);
}

int emu_start_selected(void) {
    emu_stop_game();
    pthread_mutex_lock(&g_mtx);
    int idx = g_rom_sel;
    if (idx < 0 || idx >= g_rom_count) {
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }

    const char *src_path = g_roms[idx].full_path;
    const char *ext = strrchr(src_path, '.');
    char rom_file[512];
    rom_file[0] = '\0';

    if (ext && strcasecmp(ext, ".zip") == 0) {
        clean_dir("/tmp/lcd_emu_rom");
        pid_t pid = fork();
        if (pid == 0) {
            execl("/usr/bin/unzip", "unzip", "-q", "-o", "-j", src_path, "-d", "/tmp/lcd_emu_rom", (char *)NULL);
            _exit(127);
        } else if (pid > 0) {
            int st = 0;
            waitpid(pid, &st, 0);
        }
        DIR *d = opendir("/tmp/lcd_emu_rom");
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                const char *e2 = strrchr(de->d_name, '.');
                if (e2 && (strcasecmp(e2, ".gbc") == 0 || strcasecmp(e2, ".gb") == 0 || strcasecmp(e2, ".gba") == 0)) {
                    snprintf(rom_file, sizeof(rom_file), "/tmp/lcd_emu_rom/%.255s", de->d_name);
                    break;
                }
            }
            closedir(d);
        }
        if (rom_file[0] == '\0') {
            snprintf(g_status_msg, sizeof(g_status_msg), "No .gbc/.gb/.gba in zip!");
            pthread_mutex_unlock(&g_mtx);
            return -1;
        }
    } else {
        snprintf(rom_file, sizeof(rom_file), "%s", src_path);
    }

    const char *rom_ext = strrchr(rom_file, '.');
    int is_gba = (rom_ext && strcasecmp(rom_ext, ".gba") == 0);
    const char *core_so = is_gba
        ? "/usr/lib/aarch64-linux-gnu/libretro/mgba_libretro.so"
        : "/usr/lib/aarch64-linux-gnu/libretro/gambatte_libretro.so";
    if (access(core_so, R_OK) != 0) {
        core_so = "/usr/lib/aarch64-linux-gnu/libretro/mgba_libretro.so";
    }

    FILE *rf = fopen(rom_file, "rb");
    if (!rf) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Cannot read ROM!");
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    fseek(rf, 0, SEEK_END);
    long rsz = ftell(rf);
    fseek(rf, 0, SEEK_SET);
    if (rsz <= 0 || rsz > (64 * 1024 * 1024)) {
        fclose(rf);
        snprintf(g_status_msg, sizeof(g_status_msg), "Invalid ROM size!");
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    g_rom_buf = (uint8_t *)malloc((size_t)rsz);
    if (!g_rom_buf || fread(g_rom_buf, 1, (size_t)rsz, rf) != (size_t)rsz) {
        fclose(rf);
        free(g_rom_buf); g_rom_buf = NULL;
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    fclose(rf);

    g_core.handle = dlopen(core_so, RTLD_LAZY);
    if (!g_core.handle) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Libretro core missing!");
        free(g_rom_buf); g_rom_buf = NULL;
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }

    g_core.retro_init = dlsym(g_core.handle, "retro_init");
    g_core.retro_deinit = dlsym(g_core.handle, "retro_deinit");
    g_core.retro_set_environment = dlsym(g_core.handle, "retro_set_environment");
    g_core.retro_set_video_refresh = dlsym(g_core.handle, "retro_set_video_refresh");
    g_core.retro_set_audio_sample = dlsym(g_core.handle, "retro_set_audio_sample");
    g_core.retro_set_audio_sample_batch = dlsym(g_core.handle, "retro_set_audio_sample_batch");
    g_core.retro_set_input_poll = dlsym(g_core.handle, "retro_set_input_poll");
    g_core.retro_set_input_state = dlsym(g_core.handle, "retro_set_input_state");
    g_core.retro_load_game = dlsym(g_core.handle, "retro_load_game");
    g_core.retro_unload_game = dlsym(g_core.handle, "retro_unload_game");
    g_core.retro_run = dlsym(g_core.handle, "retro_run");
    g_core.retro_get_memory_data = dlsym(g_core.handle, "retro_get_memory_data");
    g_core.retro_get_memory_size = dlsym(g_core.handle, "retro_get_memory_size");

    g_pixfmt = RETRO_PIXEL_FORMAT_0RGB1555;
    g_core.retro_set_environment(cb_env);
    g_core.retro_set_video_refresh(cb_video);
    g_core.retro_set_audio_sample(cb_audio);
    g_core.retro_set_audio_sample_batch(cb_audio_batch);
    g_core.retro_set_input_poll(cb_poll);
    g_core.retro_set_input_state(cb_input);
    g_core.retro_init();

    struct retro_game_info gi = {rom_file, g_rom_buf, (size_t)rsz, NULL};
    if (!g_core.retro_load_game(&gi)) {
        snprintf(g_status_msg, sizeof(g_status_msg), "Failed loading ROM!");
        pthread_mutex_unlock(&g_mtx);
        emu_stop_game();
        return -1;
    }

    char base[180];
    snprintf(base, sizeof(base), "%.175s", g_roms[idx].display_name);
    char *dot = strrchr(base, '.');
    if (dot) *dot = '\0';
    snprintf(g_save_path, sizeof(g_save_path), "%.290s/%.175s.sav", g_save_dir, base);

    if (g_core.retro_get_memory_data && g_core.retro_get_memory_size) {
        size_t ssz = g_core.retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
        void *sptr = g_core.retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
        if (sptr && ssz > 0 && ssz <= (8 * 1024 * 1024)) {
            FILE *sf = fopen(g_save_path, "rb");
            if (sf) {
                size_t nr = fread(sptr, 1, ssz, sf);
                (void)nr;
                fclose(sf);
            }
            g_sram_shadow = (uint8_t *)malloc(ssz);
            g_sram_size = ssz;
            if (g_sram_shadow) memcpy(g_sram_shadow, sptr, ssz);
        }
    }

    memset(g_emu_fb, 0, sizeof(g_emu_fb));
    g_status_msg[0] = '\0';
    g_playing = 1;
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

void emu_step_frame(uint16_t *fb_out) {
    pthread_mutex_lock(&g_mtx);
    if (g_playing && g_core.retro_run) {
        g_core.retro_run();
    }
    if (g_pulse_start > 0) g_pulse_start--;
    if (g_pulse_select > 0) g_pulse_select--;
    memcpy(fb_out, g_emu_fb, sizeof(g_emu_fb));
    pthread_mutex_unlock(&g_mtx);
}

void emu_render_menu(uint16_t *fb_out) {
    const uint16_t bg_main   = rgb565_be(14, 18, 26);
    const uint16_t bg_hdr    = rgb565_be(26, 33, 48);
    const uint16_t bg_sel    = rgb565_be(28, 150, 74);
    const uint16_t fg_white  = rgb565_be(240, 245, 255);
    const uint16_t fg_silver = rgb565_be(148, 158, 175);
    const uint16_t fg_green  = rgb565_be(56, 245, 142);
    const uint16_t fg_amber  = rgb565_be(255, 195, 65);

    fill_rect(fb_out, 0, TERM_Y0, LCD_W, LCD_H - TERM_Y0, bg_main);
    fill_rect(fb_out, 0, 20, LCD_W, 18, bg_hdr);
    draw_text_small(fb_out, 8, 25, "GAME BOY COLOR / GBA", fg_green, bg_hdr);

    pthread_mutex_lock(&g_mtx);
    char cnt_buf[24];
    snprintf(cnt_buf, sizeof(cnt_buf), "[%d]", g_rom_count);
    draw_text_small(fb_out, LCD_W - (int)strlen(cnt_buf) * 6 - 8, 25, cnt_buf, fg_silver, bg_hdr);

    if (g_rom_count == 0) {
        draw_text_small(fb_out, 18, 84,  "No games found yet!", fg_amber, bg_main);
        draw_text_small(fb_out, 18, 104, "Drop .zip / .gbc / .gb", fg_silver, bg_main);
        draw_text_small(fb_out, 18, 118, "files into:", fg_silver, bg_main);
        draw_text_small(fb_out, 12, 136, g_rom_dir, fg_white, bg_main);
    } else {
        const int vis_rows = 13;
        if (g_rom_sel < g_rom_scroll) g_rom_scroll = g_rom_sel;
        if (g_rom_sel >= g_rom_scroll + vis_rows) g_rom_scroll = g_rom_sel - vis_rows + 1;

        for (int i = 0; i < vis_rows && (g_rom_scroll + i) < g_rom_count; i++) {
            int idx = g_rom_scroll + i;
            int ry = 42 + i * 13;
            int is_sel = (idx == g_rom_sel);
            uint16_t rbg = is_sel ? bg_sel : bg_main;
            uint16_t rfg = is_sel ? fg_white : fg_silver;
            if (is_sel) fill_rect(fb_out, 4, ry - 2, LCD_W - 8, 12, bg_sel);

            char line[42];
            snprintf(line, sizeof(line), "%c %.35s", is_sel ? '>' : ' ', g_roms[idx].display_name);
            draw_text_small(fb_out, 8, ry, line, rfg, rbg);
        }
    }

    if (g_status_msg[0] != '\0') {
        draw_text_small(fb_out, 8, 212, g_status_msg, fg_amber, bg_main);
    }
    pthread_mutex_unlock(&g_mtx);

    fill_rect(fb_out, 0, 224, LCD_W, 16, bg_hdr);
    draw_text_small(fb_out, 6, 229, "JOY:Play  A:K2 B:K3  K1:TTY", fg_silver, bg_hdr);
}
