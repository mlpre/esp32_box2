#pragma once
#include <stdbool.h>
void wireless_start(void);
void wireless_poll(void);
void wireless_status(char out[20]);
void wireless_stop(void);
const char *hotspot_name(void);
const char *hotspot_key(void);
bool hotspot_connected(void);
