#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>
esp_err_t usb_start(void);
void usb_restore_serial(void);
bool usb_online(void);
bool usb_terminal(void);
bool usb_interrupted(void);
bool usb_terminal_closed(void);
bool usb_key(uint8_t mod, uint8_t keys[6]);
bool usb_mouse(uint8_t buttons, int x, int y, int wheel);
void usb_poll(void);
void usb_shutdown(void);
