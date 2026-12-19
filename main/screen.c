#include "screen.h"
#include "control.h"
#include "wireless.h"
#include "usb.h"
#include "box2_lcd.h"
#include "esp_heap_caps.h"
#include "ui_font.h"
#include <stdio.h>
#include <string.h>

#define WIDTH 240
#define HEIGHT 320
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

// All colors are RGB888 until written into the panel's big-endian RGB565 buffer.
enum
{
    BG = 0x09131e,
    PANEL = 0x122334,
    LINE = 0x22374a,
    TEXT = 0xf2f8ff,
    MUTED = 0x9cb4c9,
    BLUE = 0x65bdff,
    TEAL = 0x4de3bc,
    AMBER = 0xffc567,
    RED = 0xff897e,
    CAP = 0x1f3548,
};
static uint16_t *frame;

static uint16_t pixel(uint32_t rgb)
{
    uint16_t v = ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 31);
    return (uint16_t)((v << 8) | (v >> 8));
}

static void rect(int x, int y, int w, int h, uint32_t color)
{
    uint16_t value = pixel(color);
    for (int j = 0; j < h; ++j)
    {
        uint16_t *p = frame + (y + j) * WIDTH + x;
        for (int i = 0; i < w; ++i)
            p[i] = value;
    }
}

static void rounded(int x, int y, int w, int h, int r, uint32_t color)
{
    for (int row = 0; row < h; ++row)
    {
        int dy = row < r ? r - row - 1 : row >= h - r ? row - (h - r) : 0;
        int d = 0;
        while ((r - d) * (r - d) + dy * dy > r * r)
            ++d;
        rect(x + d, y + row, w - 2 * d, 1, color);
    }
}

// Only ASCII and BMP characters occur in the locally generated labels.
static uint16_t next_char(const char **p)
{
    uint8_t c = (uint8_t)*(*p)++;
    if (c < 0x80)
        return c;
    if (c < 0xc2 || c >= 0xf0)
        return '?';
    int n = c < 0xe0 ? 1 : 2;
    uint16_t code = c & (n == 1 ? 31 : 15);
    while (n--)
    {
        uint8_t part = (uint8_t)**p;
        if ((part & 0xc0) != 0x80)
            return '?';
        ++*p;
        code = (code << 6) | (part & 63);
    }
    return code;
}

static const ui_glyph_t *lookup(uint16_t code, bool title)
{
    const ui_glyph_t *table = title ? title_glyphs : body_glyphs;
    size_t lo = 0, hi = title ? COUNT(title_glyphs) : COUNT(body_glyphs);
    while (lo < hi)
    {
        size_t mid = (lo + hi) / 2;
        if (table[mid].code == code)
            return &table[mid];
        if (table[mid].code < code)
            lo = mid + 1;
        else
            hi = mid;
    }
    return code == '?' ? NULL : lookup('?', false);
}

static int text_width(const char *s)
{
    int width = 0;
    while (*s)
    {
        const ui_glyph_t *g = lookup(next_char(&s), false);
        if (g)
            width += g->advance;
    }
    return width;
}

static void draw(int x, int cy, const char *s, bool title, uint32_t fg, uint32_t bg)
{
    uint16_t ramp[16];
    for (int a = 0; a < 16; ++a)
    {
        uint32_t rgb = 0;
        for (int b = 0; b <= 16; b += 8)
            rgb |= ((((fg >> b) & 255) * a + ((bg >> b) & 255) * (15 - a)) / 15) << b;
        ramp[a] = pixel(rgb);
    }
    while (*s)
    {
        const ui_glyph_t *g = lookup(next_char(&s), title);
        if (!g)
            continue;
        const uint8_t *mask = glyph_pixels + g->offset;
        int left = x + g->left, top = cy + g->top;
        if (left < 0 || top < 0 || left + g->w > WIDTH || top + g->h > HEIGHT)
            return;
        unsigned k = 0;
        for (int j = 0; j < g->h; ++j)
        {
            uint16_t *line = frame + (top + j) * WIDTH + left;
            for (int i = 0; i < g->w; ++i, ++k)
            {
                unsigned a = (k & 1) ? mask[k >> 1] & 15 : mask[k >> 1] >> 4;
                if (a)
                    line[i] = ramp[a];
            }
        }
        x += g->advance;
    }
}

static void right(int edge, int y, const char *s, uint32_t color, uint32_t bg)
{
    draw(edge - text_width(s), y, s, false, color, bg);
}

static void header(const board_state_t *b, uint32_t accent)
{
    // A four-square mark identifies the BOX2 on every page.
    for (int i = 0; i < 4; ++i)
        rounded(13 + (i & 1) * 9, 12 + (i / 2) * 9, 7, 7, 2, i == 1 ? TEXT : accent);
    draw(37, 20, "BOX2", false, TEXT, BG);
    int pct = b->percent < 0 ? 0 : b->percent > 100 ? 100 : b->percent;
    char value[28];
    if (b->mv > 0)
        snprintf(value, sizeof(value), "%s%d%%", b->charging ? "充电中  " : "", pct);
    else
        strcpy(value, "--%");
    uint32_t color = b->charging ? TEAL : pct <= 15 && b->mv > 0 ? RED : MUTED;
    right(194, 20, value, color, BG);
    rounded(201, 13, 24, 14, 3, color);
    rect(225, 17, 2, 6, color);
    rect(203, 15, 20, 10, BG);
    if (b->mv > 0)
        rect(204, 16, (18 * pct + 50) / 100, 8, color);
    rect(12, 38, 216, 1, LINE);
}

static void row(int i, const char *name, const char *value, uint32_t color)
{
    int y = 128 + i * 30;
    if (i)
        rect(24, y - 15, 192, 1, LINE);
    draw(24, y, name, false, MUTED, PANEL);
    right(216, y, value, color, PANEL);
}

static void button(int x, int y, const char *key, const char *name, uint32_t color)
{
    rounded(x, y - 12, 24, 24, 5, CAP);
    draw(x + 12 - text_width(key) / 2, y, key, false, color, CAP);
    draw(x + 31, y, name, false, color, BG);
}

static const char *network_label(const char *status)
{
    if (!strcmp(status, "OFF"))
        return "已关闭";
    if (!strcmp(status, "NVS-ERROR"))
        return "存储异常";
    if (!strcmp(status, "AP-ERROR"))
        return "热点异常";
    if (!strcmp(status, "TCP-ERROR"))
        return "服务异常";
    return status;
}

static const char *locked_reason(const char *reason)
{
    static const struct
    {
        const char *code, *label;
    } labels[] = {
        {"TIMEOUT", "心跳超时，已停止控制"}, {"DISCONNECTED", "控制端已断开"},
        {"CANCELLED", "授权请求已过期"},     {"LOCAL STOP", "已手动停止控制"},
        {"USB STALL", "USB 传输异常"},       {"USB OFFLINE", "请连接电脑的 USB 接口"},
        {"IO FAULT", "按键读取异常"},        {"LCD FAULT", "屏幕通信异常"},
        {"STOPPED", "控制已停止"},
    };
    for (size_t i = 0; i < COUNT(labels); ++i)
        if (!strcmp(labels[i].code, reason))
            return labels[i].label;
    return "等待控制端发起请求";
}

static const char *const headings[] = {
    /* TITLES */
    "串口模式", "设备信息", "键鼠已锁定", "授权请求", "正在控制",
    "热点信息", "即将关机", "松开关机",   "设备异常"
    /* TITLES */
};
enum page
{
    SERIAL_PAGE,
    DIAG,
    LOCKED,
    REQUEST,
    ACTIVE,
    HOTSPOT,
    POWER,
    RELEASE,
    FAULT
};

// Translation is display-only: serial diagnostics and the host protocol keep their stable tokens.
bool screen_draw(const board_state_t *b, bool hid, bool info, int countdown, bool waiting)
{
    if (!frame)
    {
        frame =
            heap_caps_malloc(WIDTH * HEIGHT * sizeof(*frame), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!frame)
            return false;
    }
    control_view_t s = control_view();
    bool fault = waiting && !strcmp(s.reason, "IO FAULT");
    enum page p = countdown == 0  ? RELEASE
                  : countdown > 0 ? POWER
                  : fault         ? FAULT
                  : s.pending     ? REQUEST
                  : info          ? (hid ? HOTSPOT : DIAG)
                  : !hid          ? SERIAL_PAGE
                  : s.owner       ? ACTIVE
                                  : LOCKED;
    uint32_t accent = (p == FAULT || countdown >= 0) ? RED
                      : s.pending                    ? AMBER
                      : s.owner                      ? TEAL
                      : hid                          ? 0x64d5e9
                                                     : BLUE;
    char value[48], ip[20];
    wireless_status(ip);
    const char *address = network_label(ip);
    const char *source = (s.pending ? s.pending : s.owner) == WIFI ? "无线连接" : "USB 有线";
    const char *subtitle;
    switch (p)
    {
    case POWER:
        snprintf(value, sizeof(value), "继续按住 M 键 %d 秒", countdown);
        subtitle = value;
        break;
    case RELEASE:
        subtitle = "请松开 M 键";
        break;
    case REQUEST:
        subtitle = s.pending == WIFI ? "无线设备请求控制" : "USB 设备请求控制";
        break;
    case ACTIVE:
        subtitle = "按 L 立即停止控制";
        break;
    case DIAG:
        subtitle = "串口模式下的运行状态";
        break;
    case SERIAL_PAGE:
        subtitle = "可烧录固件和查看日志";
        break;
    case HOTSPOT:
        subtitle = s.owner ? "键鼠控制中，按 L 急停" : "使用下方密码连接热点";
        break;
    default:
        subtitle = locked_reason(s.reason);
        break;
    }
    if (waiting && !fault && countdown < 0)
        subtitle = "请松开所有按键";
    rect(0, 0, WIDTH, HEIGHT, BG);
    header(b, accent);
    draw(13, 64, headings[p], true, accent, BG);
    rounded(172, 51, 55, 26, 7, CAP);
    const char *badge = hid ? "HID" : "USB";
    draw(199 - text_width(badge) / 2, 64, badge, false, accent, CAP);
    draw(14, 95, subtitle, false, MUTED, BG);

    rounded(12, 113, 216, 121, 10, PANEL);
    if (p == HOTSPOT)
    {
        row(0, "热点名称", hotspot_name(), TEXT);
        row(1, "连接密码", hotspot_key(), AMBER);
        row(2, "设备地址", address, TEXT);
        row(3, "控制端口", "8765", TEXT);
    }
    else if (p == DIAG)
    {
        snprintf(value, sizeof(value), "%04X / %02X", b->raw, b->keys);
        row(0, "引脚状态", value, TEXT);
        snprintf(value, sizeof(value), "%d mV", b->mv);
        row(1, "电池电压", b->mv ? value : "读取中", TEXT);
        row(2, "当前模式", "串口调试", accent);
        int64_t t = now_ms() / 1000;
        snprintf(value, sizeof(value), "%02lld:%02d:%02d", (long long)(t / 3600),
                 (int)(t / 60 % 60), (int)(t % 60));
        row(3, "运行时间", value, TEXT);
    }
    else if (p == REQUEST)
    {
        row(0, "请求来源", source, AMBER);
        int seconds = 60 - (int)((now_ms() - s.since) / 1000);
        snprintf(value, sizeof(value), "%d 秒", seconds < 0 ? 0 : seconds);
        row(1, "剩余时间", value, TEXT);
        row(2, "确认授权", "长按 L 键 1 秒", AMBER);
        row(3, "忽略请求", "到期自动取消", MUTED);
    }
    else if (countdown >= 0)
    {
        row(0, "键鼠输出", "已停止", RED);
        row(1, "当前模式", hid ? "键鼠模式" : "串口模式", TEXT);
        row(2, "电池状态", b->charging ? "充电中" : "未充电", TEXT);
        row(3, "电源操作", countdown ? "松开取消" : "松开关机", accent);
    }
    else if (!hid)
    {
        row(0, "调试接口", "USB / JTAG", TEXT);
        row(1, "固件烧录", fault ? "请检查设备" : "已就绪", fault ? RED : TEAL);
        row(2, "键鼠输出", "已关闭", MUTED);
        row(3, "无线热点", "已关闭", MUTED);
    }
    else
    {
        row(0, "键鼠接口", usb_online() ? "已连接" : "未连接", usb_online() ? TEAL : AMBER);
        row(1, "控制来源", s.owner ? source : "无", s.owner ? TEAL : MUTED);
        row(2, "无线热点", hotspot_connected() ? "已连接" : address, TEXT);
        row(3, "有线串口", usb_terminal() ? "已打开" : "未打开", TEXT);
    }
    if (countdown >= 0)
    {
        for (int i = 0; i < 3; ++i)
            rounded(12 + i * 73, 255, 70, 5, 2, i < 3 - countdown ? RED : CAP);
        const char *hint = countdown ? "松开 M 键可取消关机" : "松开 M 键后关闭设备";
        draw((WIDTH - text_width(hint)) / 2, 288, hint, false, TEXT, BG);
    }
    else
    {
        button(14, 262, "Q", hid ? "切到串口" : "切到键鼠", accent);
        if (hid)
            button(127, 262, "L", s.pending ? "长按授权" : "紧急停止",
                   s.owner     ? RED
                   : s.pending ? AMBER
                               : MUTED);
        button(14, 297, "M", "长按关机", MUTED);
        if (!s.pending)
            button(127, 297, "R", info ? "返回主页" : hid ? "热点信息" : "设备信息", MUTED);
    }
    return box2_lcd_draw_bitmap(0, 0, WIDTH, HEIGHT, frame) == ESP_OK;
}
