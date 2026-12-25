#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    USB_MIC,
    USB_SPEAKER,
} usb_audio_stream_t;

typedef enum
{
    AUDIO_UNAVAILABLE,
    AUDIO_IDLE,
    AUDIO_ACTIVE,
} usb_audio_state_t;

void usb_audio_init(void);
void usb_audio_stream(usb_audio_stream_t stream, bool enable);
void usb_audio_volume(int16_t db256, bool muted);
void usb_audio_shutdown(void);
usb_audio_state_t usb_audio_state(usb_audio_stream_t stream);
