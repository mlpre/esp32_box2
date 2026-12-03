#include "monitor_screen.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define W MONITOR_SCREEN_WIDTH
#define H MONITOR_SCREEN_HEIGHT
#define RGB(r, g, b) ((uint16_t)(((r) & 0xf8) << 8 | ((g) & 0xfc) << 3 | ((b) >> 3)))

static const uint16_t INK = RGB(237, 242, 248);
static const uint16_t DIM = RGB(164, 179, 195);
static const uint16_t BG = RGB(11, 16, 23);
static const uint16_t PANEL = RGB(21, 28, 39);
static const uint16_t LINE = RGB(43, 53, 68);
static const uint16_t CYAN = RGB(114, 232, 213);
static const uint16_t VIOLET = RGB(181, 188, 251);
static const uint16_t AMBER = RGB(255, 200, 124);
static const uint16_t RED = RGB(255, 139, 155);

typedef struct {
    uint16_t code;
    uint16_t offset;
    uint8_t width, height, advance;
    int8_t left, top;
} glyph_t;

typedef struct {
    const glyph_t *glyphs;
    const uint8_t *bitmap;
    unsigned count;
    int baseline;
} font_t;

#include "monitor_fonts.inc"

static uint16_t *s_pixels;

static uint16_t swap16(uint16_t color)
{
    return (uint16_t)((color << 8) | (color >> 8));
}

static void rect(int x, int y, int w, int h, uint16_t ink)
{
    uint16_t color = swap16(ink);
    if (x < 0) {
        w += x;
        x = 0;
    }
    if (y < 0) {
        h += y;
        y = 0;
    }
    if (x + w > W) {
        w = W - x;
    }
    if (y + h > H) {
        h = H - y;
    }
    if (w <= 0 || h <= 0) {
        return;
    }
    for (int row = y; row < y + h; ++row) {
        uint16_t *out = s_pixels + row * W + x;
        for (int i = 0; i < w; ++i) {
            out[i] = color;
        }
    }
}

static void round_rect(int x, int y, int w, int h, int radius, uint16_t color)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    if (radius * 2 > w) {
        radius = w / 2;
    }
    if (radius * 2 > h) {
        radius = h / 2;
    }
    rect(x, y + radius, w, h - radius * 2, color);
    for (int i = 0; i < radius; ++i) {
        int drop = 0, vertical = radius - i - 1;
        while (drop < radius && (radius - drop - 1) * (radius - drop - 1) +
               vertical * vertical >= radius * radius) {
            ++drop;
        }
        rect(x + drop, y + i, w - 2 * drop, 1, color);
        rect(x + drop, y + h - i - 1, w - 2 * drop, 1, color);
    }
}

static void card(int x, int y, int w, int h, uint16_t border, uint16_t color)
{
    round_rect(x, y, w, h, 12, border);
    round_rect(x + 1, y + 1, w - 2, h - 2, 11, color);
}

static uint16_t mix(uint16_t back, uint16_t front, unsigned alpha)
{
    if (alpha == 3) {
        return front;
    }
    unsigned r = ((back >> 11) * (3 - alpha) + (front >> 11) * alpha + 1) / 3;
    unsigned g = (((back >> 5) & 63) * (3 - alpha) + ((front >> 5) & 63) * alpha + 1) / 3;
    unsigned b = ((back & 31) * (3 - alpha) + (front & 31) * alpha + 1) / 3;
    return (uint16_t)(r << 11 | g << 5 | b);
}

static uint16_t next_char(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    unsigned c = *s++;
    if ((c & 0xf0) == 0xe0 && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80) {
        c = ((c & 15) << 12) | ((s[0] & 63) << 6) | (s[1] & 63);
        s += 2;
    } else if ((c & 0xe0) == 0xc0 && (*s & 0xc0) == 0x80) {
        c = ((c & 31) << 6) | (*s++ & 63);
    } else if (c >= 128) {
        c = '?';
        while ((*s & 0xc0) == 0x80) {
            ++s;
        }
    }
    *p = (const char *)s;
    return (uint16_t)c;
}

static const glyph_t *lookup(const font_t *font, uint16_t code)
{
    unsigned lo = 0, hi = font->count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (font->glyphs[mid].code < code) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < font->count && font->glyphs[lo].code == code ? &font->glyphs[lo] : NULL;
}

static int width(const font_t *font, const char *text)
{
    int total = 0;
    while (*text) {
        const glyph_t *g = lookup(font, next_char(&text));
        total += g ? g->advance : 0;
    }
    return total;
}

static void text(int x, int y, const font_t *font, const char *value, uint16_t color)
{
    while (*value && x < W) {
        const glyph_t *g = lookup(font, next_char(&value));
        if (!g) {
            continue;
        }
        const uint8_t *bits = font->bitmap + g->offset;
        for (int row = 0; row < g->height; ++row) {
            int py = y + font->baseline + g->top + row;
            if (py < 0 || py >= H) {
                continue;
            }
            for (int col = 0; col < g->width; ++col) {
                int px = x + g->left + col;
                unsigned i = row * g->width + col;
                unsigned alpha = (bits[i / 4] >> ((i % 4) * 2)) & 3;
                if (alpha && px >= 0 && px < W) {
                    uint16_t *out = &s_pixels[py * W + px];
                    *out = swap16(mix(swap16(*out), color, alpha));
                }
            }
        }
        x += g->advance;
    }
}

static void right(int x, int y, const font_t *font, const char *value, uint16_t color)
{
    text(x - width(font, value), y, font, value, color);
}

static void summary(int x, int y, int max_width, unsigned lines, const char *value)
{
    while (*value && lines) {
        while (*value == ' ') {
            ++value;
        }
        const char *end = value, *space = NULL;
        const int limit = max_width - (lines == 1 ? width(&font_ui, "...") : 0);
        int pixels = 0;
        while (*end) {
            const glyph_t *g = lookup(&font_ui, (unsigned char)*end);
            pixels += g ? g->advance : 0;
            if (pixels > limit) {
                break;
            }
            if (*end == ' ') {
                space = end;
            }
            ++end;
        }
        if (*end && space && lines > 1) {
            end = space;
        }
        char line[192];
        int n = (int)(end - value);
        if (!n) {
            return;
        }
        snprintf(line, sizeof(line), "%.*s%s", n, value, *end && lines == 1 ? "..." : "");
        text(x, y, &font_ui, line, DIM);
        value = end;
        y += 17;
        --lines;
    }
}

static void local_time(int64_t at, const char *format, char out[24])
{
    strcpy(out, "--");
    if (at > 0) {
        time_t epoch = (time_t)(at + 8 * 3600);
#ifdef _WIN32
        struct tm tm;
        if (!gmtime_s(&tm, &epoch)) {
            strftime(out, 24, format, &tm);
        }
#else
        struct tm tm;
        if (gmtime_r(&epoch, &tm)) {
            strftime(out, 24, format, &tm);
        }
#endif
    }
}

static void header(const monitor_data_t *data, const monitor_screen_view_t *view)
{
    text(16, 17, &font_title, "Codex 重置", INK);
    const char *status = "连接中";
    uint16_t color = DIM;
    if (view->state == SCREEN_READY) {
        status = "在线";
        color = CYAN;
        if (monitor_is_fresh(data->status_at, view->now, MONITOR_STATUS_FRESH_SECONDS)) {
            switch (data->service) {
            case STATUS_DEGRADED: status = "异常"; color = AMBER; break;
            case STATUS_OUTAGE: status = "故障"; color = RED; break;
            case STATUS_MAINTENANCE: status = "维护"; color = AMBER; break;
            default: break;
            }
        }
    } else if (view->state == SCREEN_SYNCING) {
        status = "同步中";
    } else if (view->state == SCREEN_STALE) {
        status = "已过期";
        color = AMBER;
    } else if (view->state == SCREEN_OFFLINE) {
        status = "离线";
        color = AMBER;
    }
    const int status_x = 224 - width(&font_ui, status);
    round_rect(status_x - 11, 24, 5, 5, 2, color);
    text(status_x, 18, &font_ui, status, color);
}

static void footer(const monitor_screen_view_t *view)
{
    rect(16, 281, 208, 1, LINE);
    char when[24] = "--:--:--";
    if (view->now >= MONITOR_MIN_EPOCH) {
        local_time(view->now, "%H:%M:%S", when);
    }
    char line[48];
    snprintf(line, sizeof(line), "北京时间  %s", when);
    text((W - width(&font_head, line)) / 2, 288, &font_head, line, INK);
}

static void odds(int x, int value, const char *label, bool known, uint16_t color)
{
    card(x, 76, 100, 81, LINE, PANEL);
    text(x + 11, 85, &font_ui, label, DIM);
    char number[8];
    if (known) {
        snprintf(number, sizeof(number), "%d", value);
    } else {
        strcpy(number, "--");
    }
    int number_x = x + (known && value == 100 ? 8 : 10);
    text(number_x, 102, &font_value, number, color);
    if (known) {
        text(number_x + 1 + width(&font_value, number), 121, &font_ui, "%", color);
    }
}

static void home(const monitor_data_t *data)
{
    text(16, 49, &font_title, "重置预测", INK);
    const char *confidence = "置信 --";
    if (strcmp(data->confidence, "low") == 0) {
        confidence = "置信 低";
    } else if (strcmp(data->confidence, "medium") == 0) {
        confidence = "置信 中";
    } else if (strcmp(data->confidence, "high") == 0) {
        confidence = "置信 高";
    }
    right(224, 52, &font_ui, confidence, DIM);
    odds(16, data->odds24, "24 小时", data->forecast_at > 0, CYAN);
    odds(124, data->odds48, "48 小时", data->forecast_at > 0, VIOLET);

    const monitor_event_t *event = &data->last_announced;
    rect(16, 172, 208, 1, LINE);
    text(16, 182, &font_title, "最新重置公告", INK);
    if (!event->at) {
        text(16, 210, &font_ui, data->timeline_at ? "暂无已发布公告" : "等待首次同步", DIM);
        return;
    }

    if (event->global) {
        right(224, 205, &font_ui, "全局", DIM);
    }
    char when[24];
    local_time(event->at, "%Y-%m-%d %H:%M", when);
    text(16, 205, &font_ui, when, DIM);
    if (event->summary[0]) {
        summary(16, 224, 208, 3, event->summary);
    } else {
        text(16, 224, &font_ui, "暂无公告摘要", DIM);
    }
}

static void setup(const monitor_screen_view_t *view)
{
    text(16, 26, &font_head, "连接 Wi-Fi", INK);
    text(16, 56, &font_ui, "用手机连接以下热点", DIM);
    text(16, 73, &font_ui, "再用浏览器打开配网页", DIM);
    card(16, 91, 208, 142, LINE, PANEL);
    text(28, 101, &font_ui, "热点名称", CYAN);
    text(28, 122, &font_ui, view->ap_name, INK);
    text(28, 149, &font_ui, "热点密码", CYAN);
    text(28, 167, &font_head, view->ap_password, INK);
    text(28, 200, &font_ui, "http://192.168.4.1", VIOLET);
    if (view->state == SCREEN_JOINING) {
        text(16, 246, &font_ui, "正在连接家庭网络", CYAN);
    } else if (view->state == SCREEN_JOIN_FAILED) {
        text(16, 246, &font_ui, "连接失败，请检查名称和密码", AMBER);
    } else {
        text(16, 246, &font_ui, "请选择 2.4 GHz 网络", DIM);
    }
}

void monitor_screen_render(uint16_t *pixels, const monitor_data_t *data,
                           const monitor_screen_view_t *view)
{
    s_pixels = pixels;
    rect(0, 0, W, H, BG);
    if (view->state == SCREEN_SETUP || view->state == SCREEN_JOINING || view->state == SCREEN_JOIN_FAILED) {
        setup(view);
        footer(view);
        return;
    }
    header(data, view);
    home(data);
    footer(view);
}
