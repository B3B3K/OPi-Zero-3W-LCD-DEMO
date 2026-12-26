#ifndef LCD_HAT_EMU_LIBRETRO_H
#define LCD_HAT_EMU_LIBRETRO_H

#include <stdint.h>
#include <sys/types.h>

#define RETRO_DEVICE_ID_JOYPAD_B      0
#define RETRO_DEVICE_ID_JOYPAD_SELECT 2
#define RETRO_DEVICE_ID_JOYPAD_START  3
#define RETRO_DEVICE_ID_JOYPAD_UP     4
#define RETRO_DEVICE_ID_JOYPAD_DOWN   5
#define RETRO_DEVICE_ID_JOYPAD_LEFT   6
#define RETRO_DEVICE_ID_JOYPAD_RIGHT  7
#define RETRO_DEVICE_ID_JOYPAD_A      8

void emu_init(const char *rom_dir, uid_t owner_uid, gid_t owner_gid);
void emu_refresh_roms(void);
int  emu_rom_count(void);
void emu_menu_move(int delta);
int  emu_selected_index(void);
int  emu_start_selected(void);
void emu_stop_game(void);
int  emu_is_playing(void);
void emu_set_button(unsigned id, int16_t pressed);
void emu_pulse_start(int frames);
void emu_pulse_select(int frames);
void emu_set_exit_hold_pct(int pct);
void emu_step_frame(uint16_t *fb_out);
void emu_flush_sram(int force);
void emu_render_menu(uint16_t *fb_out);

#endif /* LCD_HAT_EMU_LIBRETRO_H */
