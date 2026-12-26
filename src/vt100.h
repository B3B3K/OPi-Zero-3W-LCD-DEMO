#ifndef LCD_HAT_VT100_H
#define LCD_HAT_VT100_H

#include <stdint.h>
#include <sys/types.h>
#include "config.h"

void vt100_init(const char *login_user);
void vt100_poll_ptys(void);
void vt100_send_key(int tty_idx, const char *seq);
void vt100_send_arrow(int tty_idx, int dir); /* 0=UP, 1=DOWN, 2=RIGHT, 3=LEFT */
pid_t vt100_get_fg_program(int tty_idx, int *is_htop_out);
void vt100_toggle_htop_or_kill(int tty_idx);
void vt100_render_cells(int tty_idx, uint16_t *fb, uint32_t frame_idx);
void vt100_shutdown(void);

#endif /* LCD_HAT_VT100_H */
