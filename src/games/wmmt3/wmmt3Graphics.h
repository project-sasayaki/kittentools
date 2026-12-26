#pragma once

void wmmt3_install_graphics_hooks(void);
void wmmt3_set_window_title(const char *title);
void wmmt3_configure_resolution(void);
/* After wmmt3_configure_resolution. */
void wmmt3_log_display_settings(void);
