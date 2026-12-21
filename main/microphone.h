#pragma once
#include <stdbool.h>

typedef enum
{
    MIC_UNAVAILABLE,
    MIC_IDLE,
    MIC_ACTIVE,
} microphone_state_t;

void microphone_init(void);
void microphone_stream(bool enable);
void microphone_shutdown(void);
microphone_state_t microphone_state(void);
