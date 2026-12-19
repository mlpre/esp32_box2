#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    NONE,
    USB,
    WIFI
} source_t;
typedef struct
{
    source_t owner, pending;
    const char *reason;
    uint32_t ticket;
    int64_t since;
} control_view_t;
const char *source_name(source_t src);
control_view_t control_view(void);
int64_t now_ms(void);
void control_tick(bool ready);
void control_stop(const char *reason);
void control_lost(source_t src);
void control_grant(uint32_t ticket);
void control_command(source_t src, char *line, char reply[192]);
