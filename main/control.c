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
static uint32_t seq;
static int64_t last_ping, key_until, mouse_until, releasing_since;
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
    key_until = mouse_until = seq = 0;
    releasing_since = now_ms();
}
void control_lost(source_t src)
{
    if (state.owner == src || state.pending == src)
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
    if (!ready && (state.owner || state.pending))
        control_stop("LOCKED");
    if (state.owner && now - last_ping >= 500)
        control_stop("TIMEOUT");
    if (state.pending && now - state.since >= 60000)
        control_stop("CANCELLED");
    if (!online)
        return;
    if (key_until && now >= key_until)
    {
        key_until = 0;
        key_up = true;
        releasing_since = now;
    }
    if (mouse_until && now >= mouse_until)
    {
        mouse_until = 0;
        mouse_up = true;
        releasing_since = now;
    }
    uint8_t empty[6] = {0};
    if (key_up && usb_key(0, empty))
        key_up = false;
    if (mouse_up && usb_mouse(0, 0, 0, 0))
        mouse_up = false;
    if (state.owner && (key_up || mouse_up) && now - releasing_since > 80)
        control_stop("USB STALL");
}

void control_grant(uint32_t ticket)
{
    if (!ready || !state.pending || state.ticket != ticket || !ticket)
        return;
    state.owner = state.pending;
    state.pending = NONE;
    state.since = last_ping = now_ms();
    state.reason = "ACTIVE";
    seq = 0;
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
        snprintf(out, 192, "BOX2 1 %lld %s %s %" PRIu32 " %s %s\n", (long long)now,
                 source_name(state.owner), source_name(state.pending),
                 src == state.owner || src == state.pending ? state.ticket : 0, ip, state.reason);
        return;
    }
    if (n == 1 && !strcmp(v[0], "STOP"))
    {
        control_lost(src);
        strcpy(out, "OK\n");
        return;
    }
    if (!ready)
    {
        strcpy(out, "ERR disabled\n");
        return;
    }
    if (n == 1 && !strcmp(v[0], "CLAIM"))
    {
        if (state.owner || state.pending || key_up || mouse_up)
        {
            strcpy(out, "ERR busy\n");
            return;
        }
        state = (control_view_t){
            .ticket = esp_random() | 1U, .pending = src, .since = now, .reason = "HOLD L"};
        snprintf(out, 192, "WAIT %" PRIu32 "\n", state.ticket);
        return;
    }
    if (src != state.owner)
    {
        strcpy(out, "ERR locked\n");
        return;
    }
    int64_t a[16] = {0};
    if (n < 4 || !number(v[1], 1, UINT32_MAX, &a[1]) || !number(v[2], 1, UINT32_MAX, &a[2]) ||
        !number(v[3], 0, INT64_MAX, &a[3]))
        return;
    if (a[1] != state.ticket || a[3] < now || a[3] > now + 500 || a[2] < seq || a[2] > seq + 1ULL)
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
        last_ping = now;
    }
    else if (n == 4 && !strcmp(v[0], "RELEASE"))
    {
        key_until = mouse_until = 0;
        key_up = mouse_up = true;
        releasing_since = now;
    }
    else if (n >= 6 && n <= 12 && !strcmp(v[0], "K"))
    {
        if (!number(v[4], 1, 2000, &a[4]) || !number(v[5], 0, 255, &a[5]))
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
        if (!number(v[4], 1, 2000, &a[4]) || !number(v[5], 0, 7, &a[5]))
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
