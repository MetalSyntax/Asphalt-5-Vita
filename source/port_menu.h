#ifndef PORT_MENU_H
#define PORT_MENU_H

#include <stdint.h>

void port_menu_init(void);
uint32_t port_menu_binding(int idx);
int port_menu_stick_dpad(void);
int port_menu_deadzone_raw(void);

#endif
