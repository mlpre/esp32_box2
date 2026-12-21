// All session state and HID transfers are owned by the main task.
#include "control.h"
#include "usb.h"
#include "wireless.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <inttypes.h>

static control_view_t state = {.reason = "STARTUP"};
static uint32_t session_id, seq;
static int64_t key_until, mouse_until;
static bool ready, key_up = true, mouse_up = true;
static bool connected;

int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}
control_view_t control_view(void)
{
    return state;
}
const char *source_name(source_t s)
{
    return s == USB ? "USB" : s == WIFI ? "WIFI" : "NONE";
}

void control_stop(const char *reason)
{
    state = (control_view_t){.reason = reason};
    key_up = mouse_up = true;
    key_until = mouse_until = 0;
    session_id = seq = 0;
}
void control_lost(source_t src)
{
    if (state.owner == src)
        control_stop("DISCONNECTED");
}

void control_tick(bool permitted)
{
    bool online = usb_online();
    int64_t now = now_ms();
    if (usb_interrupted() || connected != online)
    {
        connected = online;
        control_stop(online ? "USB CONNECTED" : "USB OFFLINE");
    }
    ready = permitted && online;
    if (!ready && state.owner)
        control_stop("STOPPED");
    if (!online)
        return;
    if (key_until && now >= key_until)
    {
        key_until = 0;
        key_up = true;
    }
    if (mouse_until && now >= mouse_until)
    {
        mouse_until = 0;
        mouse_up = true;
    }
    uint8_t empty[6] = {0};
    if (key_up && usb_key(0, empty))
        key_up = false;
    if (mouse_up && usb_mouse(0, 0, 0, 0))
        mouse_up = false;
}

static bool number(const char *s, int64_t lo, int64_t hi, int64_t *out)
{
    char *end;
    errno = 0;
    int64_t v = strtoll(s, &end, 10);
    if (errno || *end || end == s || v < lo || v > hi)
        return false;
    *out = v;
    return true;
}

// ASCII protocol with exact field counts. Replies never echo user input.
void control_command(source_t src, char *line, char out[192])
{
    char *v[16], *ctx = NULL;
    int n = 0;
    strcpy(out, "ERR syntax\n");
    for (char *p = strtok_r(line, " ", &ctx); p; p = strtok_r(NULL, " ", &ctx))
    {
        if (n == 16)
            return;
        v[n++] = p;
    }
    if (!n)
        return;
    int64_t now = now_ms();
    if (n == 1 && !strcmp(v[0], "STATUS"))
    {
        char ip[20];
        wireless_status(ip);
        // Preserve the v1 status layout. There is no pending approval.
        snprintf(out, 192, "BOX2 1 %lld %s NONE %" PRIu32 " %s %s\n", (long long)now,
                 source_name(state.owner), src == state.owner ? session_id : 0, ip, state.reason);
        return;
    }
    if (n == 1 && !strcmp(v[0], "STOP"))
    {
        if (src == state.owner)
            control_stop("STOPPED");
        strcpy(out, "OK\n");
        return;
    }
    if (!ready)
    {
        strcpy(out, "ERR disabled\n");
        return;
    }
    if (n == 1 && (!strcmp(v[0], "OPEN") || !strcmp(v[0], "CLAIM")))
    {
        if (state.owner)
        {
            strcpy(out, "ERR busy\n");
            return;
        }
        state = (control_view_t){.owner = src, .reason = "ACTIVE"};
        session_id = esp_random() | 1U;
        seq = 0;
        // Older controllers expect WAIT followed by STATUS. Both commands
        // open the session immediately, without waiting for a button press.
        snprintf(out, 192, "%s %" PRIu32 "\n", !strcmp(v[0], "CLAIM") ? "WAIT" : "OK", session_id);
        return;
    }
    if (src != state.owner)
    {
        strcpy(out, "ERR session\n");
        return;
    }
    int64_t a[16] = {0};
    if (n < 4 || !number(v[1], 1, UINT32_MAX, &a[1]) || !number(v[2], 1, UINT32_MAX, &a[2]) ||
        !number(v[3], 0, INT64_MAX, &a[3]))
        return;
    // The source, session and sequence keep the two transports from mixing
    // reports. New controllers send 0 in the legacy deadline field.
    if (a[1] != session_id || (a[3] && a[3] < now) || a[2] < seq || a[2] > seq + 1ULL)
    {
        strcpy(out, "ERR stale\n");
        return;
    }
    if (a[2] == seq)
    {
        strcpy(out, "OK\n");
        return;
    }
    bool sent = true;
    if (n == 4 && !strcmp(v[0], "PING"))
    {
        // Optional for v1 clients. Idle connections have no heartbeat deadline.
    }
    else if (n == 4 && !strcmp(v[0], "RELEASE"))
    {
        key_until = mouse_until = 0;
        key_up = mouse_up = true;
    }
    else if (n >= 6 && n <= 12 && !strcmp(v[0], "K"))
    {
        if (!number(v[4], 1, UINT32_MAX, &a[4]) || !number(v[5], 0, 255, &a[5]))
            return;
        uint8_t keys[6] = {0};
        for (int i = 6; i < n; i++)
        {
            if (!number(v[i], 4, 115, &a[i]))
                return;
            keys[i - 6] = a[i];
        }
        sent = !key_up && !mouse_up && usb_key(a[5], keys);
        if (sent)
            key_until = now + a[4];
    }
    else if (n == 9 && !strcmp(v[0], "M"))
    {
        if (!number(v[4], 1, UINT32_MAX, &a[4]) || !number(v[5], 0, 7, &a[5]))
            return;
        for (int i = 6; i < 9; i++)
            if (!number(v[i], -127, 127, &a[i]))
                return;
        sent = !key_up && !mouse_up && usb_mouse(a[5], a[6], a[7], a[8]);
        if (sent)
            mouse_until = a[5] ? now + a[4] : 0;
    }
    else
        return;
    if (!sent)
    {
        strcpy(out, "RETRY\n");
        return;
    }
    seq = a[2];
    strcpy(out, "OK\n");
}
