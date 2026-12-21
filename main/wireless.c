#include "wireless.h"
#include "control.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define PORT 8765
static bool started;
static atomic_bool linked;
static atomic_bool link_lost;
static const char ssid[] = "HID";
static const char pass[] = "12345678";
static atomic_bool listen_failed;
const char *hotspot_name(void)
{
    return ssid;
}
const char *hotspot_key(void)
{
    return pass;
}
bool hotspot_connected(void)
{
    return linked;
}
static atomic_bool stopping;
static const char *label = "OFF";
static QueueHandle_t requests, responses;

static void on_network(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (stopping)
        return;
    if (id == WIFI_EVENT_AP_STACONNECTED)
        linked = true;
    if (id == WIFI_EVENT_AP_STADISCONNECTED || id == WIFI_EVENT_AP_STOP)
    {
        linked = false;
        link_lost = true;
    }
}

// Allow one connection on this private AP at a time. A zero-length frame is a
// disconnect barrier: it must reach main before a subsequent session can start.
static bool exchange(int fd, char frame[160])
{
    char answer[192];
    if (!xQueueSend(requests, frame, portMAX_DELAY) ||
        !xQueueReceive(responses, answer, portMAX_DELAY))
        return false;
    if (fd < 0)
        return true;
    size_t at = 0, n = strlen(answer);
    while (at < n)
    {
        int sent = send(fd, answer + at, n - at, 0);
        if (sent <= 0)
            return false;
        at += sent;
    }
    return true;
}
static void session(int fd)
{
    char frame[160] = {0}, buf[256];
    size_t used = 0;
    while (linked && !stopping)
    {
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        for (int i = 0; i < n; i++)
        {
            if (buf[i] == '\n')
            {
                frame[used] = 0;
                if (!used || !exchange(fd, frame))
                    return;
                used = 0;
            }
            else if (buf[i] < 32 || buf[i] > 126 || used + 1 >= sizeof(frame))
                return;
            else
                frame[used++] = buf[i];
        }
    }
}
static void server(void *arg)
{
    int listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in addr = {
        .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (listener < 0 || bind(listener, (struct sockaddr *)&addr, sizeof(addr)) ||
        listen(listener, 1))
    {
        listen_failed = true;
        if (listener >= 0)
            close(listener);
        vTaskDelete(NULL);
        return;
    }
    while (!stopping)
    {
        int fd = accept(listener, NULL, NULL);
        if (fd < 0)
        {
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }
        struct timeval tv = {.tv_sec = 4};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int on = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
        // A quiet controller is still connected. Let TCP detect a dead peer
        // without requiring commands every few hundred milliseconds.
        int idle = 5, interval = 2, probes = 3;
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
        setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &probes, sizeof(probes));
        session(fd);
        char closed[160] = {0};
        exchange(-1, closed);
        close(fd);
    }
    close(listener);
    vTaskDelete(NULL);
}
void wireless_poll(void)
{
    char frame[160], reply[192] = {0};
    if (atomic_exchange(&link_lost, false) || !linked)
        control_lost(WIFI);
    if (!requests || !xQueueReceive(requests, frame, 0))
        return;
    if (!linked || !*frame)
        control_lost(WIFI);
    else
        control_command(WIFI, frame, reply);
    xQueueSend(responses, reply, 0);
}
void wireless_status(char out[20])
{
    snprintf(out, 20, "%s", listen_failed ? "TCP-ERROR" : started ? "192.168.4.1" : label);
}

void wireless_start(void)
{
    label = "NVS-ERROR";
    if (nvs_flash_init() != ESP_OK)
        return;
    label = "AP-ERROR";
    if (esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK ||
        !esp_netif_create_default_wifi_ap())
        return;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init) != ESP_OK || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK)
        return;
    wifi_config_t cfg = {0};
    memcpy(cfg.ap.ssid, ssid, strlen(ssid));
    cfg.ap.ssid_len = strlen(ssid);
    memcpy(cfg.ap.password, pass, sizeof(pass));
    cfg.ap.channel = 6;
    cfg.ap.max_connection = 1;
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    if (esp_wifi_set_config(WIFI_IF_AP, &cfg) != ESP_OK ||
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_network, NULL) != ESP_OK ||
        esp_wifi_start() != ESP_OK)
        return;
    started = true;
    requests = xQueueCreate(1, 160);
    responses = xQueueCreate(1, 192);
    if (!requests || !responses || xTaskCreate(server, "box2-ap", 4096, NULL, 4, NULL) != pdPASS)
    {
        listen_failed = true;
    }
}
void wireless_stop(void)
{
    stopping = true;
    if (started)
        esp_wifi_stop();
}
