#ifndef LCD_HAT_X11_MIRROR_H
#define LCD_HAT_X11_MIRROR_H

#include <stdint.h>

int  x11_mirror_init(void);
int  x11_mirror_render(uint16_t *fb_out, int holding_left);
void x11_input_move(int dx, int dy);
void x11_input_button(unsigned int btn, int down);
void x11_input_click(unsigned int btn);
void x11_input_ctrl_c(void);
void x11_input_ctrl_v(void);
void x11_input_alt_tab_step(int *alt_held);
void x11_input_alt_release(int *alt_held);
void x11_mirror_shutdown(void);

#endif /* LCD_HAT_X11_MIRROR_H */
