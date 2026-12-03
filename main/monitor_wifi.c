#include "monitor_wifi.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_http_server.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#define STA_READY BIT0
#define AUTO_SETUP_MS 45000

static const char *TAG = "monitor_wifi";
static EventGroupHandle_t s_flags;
static QueueHandle_t s_setup_queue;
static esp_netif_t *s_ap_netif;
static httpd_handle_t s_portal;
static char s_ap_name[24];
static char s_ap_password[13];
static nvs_handle_t s_store;
static _Atomic monitor_wifi_state_t s_state = WIFI_VIEW_CONNECTING;
extern const char setup_start[] asm("_binary_monitor_setup_html_start");

static void wifi_event(void *unused, esp_event_base_t base, int32_t id, void *arg)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_flags, STA_READY);
    } else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
               (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) {
        xEventGroupClearBits(s_flags, STA_READY);
    }
}

bool monitor_wifi_ready(void)
{
    return s_flags && (xEventGroupGetBits(s_flags) & STA_READY);
}

monitor_wifi_view_t monitor_wifi_view(void)
{
    return (monitor_wifi_view_t) {
        .state = s_state, .ap_name = s_ap_name, .ap_password = s_ap_password,
    };
}

static bool from_setup_ap(httpd_req_t *req)
{
    esp_netif_ip_info_t ip;
    struct sockaddr_storage addr;
    socklen_t len = sizeof(addr);
    if (esp_netif_get_ip_info(s_ap_netif, &ip) != ESP_OK ||
        getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&addr, &len) != 0) {
        return false;
    }
    if (addr.ss_family == AF_INET) {
        return ((struct sockaddr_in *)&addr)->sin_addr.s_addr == ip.ip.addr;
    }
#if CONFIG_LWIP_IPV6
    if (addr.ss_family == AF_INET6) {
        const struct in6_addr *in6 = &((struct sockaddr_in6 *)&addr)->sin6_addr;
        return IN6_IS_ADDR_V4MAPPED(in6) &&
               memcmp(in6->s6_addr + 12, &ip.ip.addr, sizeof(ip.ip.addr)) == 0;
    }
#endif
    return false;
}

static esp_err_t portal_home(httpd_req_t *req)
{
    if (!from_setup_ap(req)) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Connect to the setup Wi-Fi");
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, setup_start);
}

static esp_err_t portal_join(httpd_req_t *req)
{
    char type[40];
    if (!from_setup_ap(req) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcmp(type, "application/json") != 0) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Open the BOX2 setup page");
    }
    char body[640];
    if (!req->content_len || req->content_len >= sizeof(body)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
    }
    size_t used = 0;
    while (used < req->content_len) {
        int read = httpd_req_recv(req, body + used, req->content_len - used);
        if (read <= 0) {
            return ESP_FAIL;
        }
        used += read;
    }
    body[used] = '\0';
    cJSON *json = cJSON_ParseWithOpts(body, NULL, true);
    const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "ssid"));
    const char *password = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "password"));
    size_t ssid_len = ssid ? strlen(ssid) : 0;
    size_t pass_len = password ? strlen(password) : 0;
    wifi_config_t config = {0};
    bool accepted = ssid_len && ssid_len <= sizeof(config.sta.ssid) && password &&
                    (!pass_len || (pass_len >= 8 && pass_len < sizeof(config.sta.password)));
    if (accepted) {
        memcpy(config.sta.ssid, ssid, ssid_len);
        memcpy(config.sta.password, password, pass_len);
        config.sta.threshold.authmode = pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    }
    cJSON_Delete(json);
    if (!accepted) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "SSID 1-32 bytes, password 8-63 bytes");
    }
    xQueueOverwrite(s_setup_queue, &config);
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_sendstr(req, "Connecting");
}

static esp_err_t start_portal(void)
{
    wifi_config_t ap = {0};
    memcpy(ap.ap.ssid, s_ap_name, strlen(s_ap_name));
    memcpy(ap.ap.password, s_ap_password, strlen(s_ap_password));
    ap.ap.channel = 1;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 2;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "enable setup AP");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "configure setup AP");
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    ESP_RETURN_ON_ERROR(httpd_start(&s_portal, &config), TAG, "start setup page");
    const httpd_uri_t home = { .uri = "/", .method = HTTP_GET, .handler = portal_home };
    const httpd_uri_t join = { .uri = "/wifi", .method = HTTP_POST, .handler = portal_join };
    esp_err_t err = httpd_register_uri_handler(s_portal, &home);
    if (err == ESP_OK) {
        err = httpd_register_uri_handler(s_portal, &join);
    }
    if (err != ESP_OK) {
        httpd_stop(s_portal);
        s_portal = NULL;
    }
    return err;
}

static esp_err_t start_station(wifi_config_t *config)
{
    esp_wifi_disconnect();
    xEventGroupClearBits(s_flags, STA_READY);
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, config),
                        TAG, "set station config");
    return esp_wifi_connect();
}

static void wifi_task(void *unused)
{
    wifi_config_t credentials = {0};
    size_t size = sizeof(credentials);
    bool setup = nvs_get_blob(s_store, "station", &credentials, &size) != ESP_OK ||
                 size != sizeof(credentials) || !credentials.sta.ssid[0];
    bool retry_saved = !setup;
    bool testing = false;
    TickType_t since = xTaskGetTickCount();
    TickType_t last_retry = since;
    if (!setup) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(start_station(&credentials));
    }
    while (true) {
        TickType_t now = xTaskGetTickCount();
        if (!setup && !monitor_wifi_ready() &&
            now - since >= pdMS_TO_TICKS(AUTO_SETUP_MS)) {
            setup = true;
        }
        if (setup && !s_portal) {
            if (start_portal() != ESP_OK) {
                s_state = WIFI_VIEW_OFFLINE;
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
            s_state = WIFI_VIEW_SETUP;
        }
        if (setup && xQueueReceive(s_setup_queue, &credentials, 0) == pdTRUE) {
            retry_saved = false;
            testing = start_station(&credentials) == ESP_OK;
            since = last_retry = now;
            s_state = testing ? WIFI_VIEW_SETUP_JOINING : WIFI_VIEW_SETUP_FAILED;
        }
        if (monitor_wifi_ready() && (testing || retry_saved)) {
            if (testing) {
                esp_err_t err = nvs_set_blob(s_store, "station", &credentials, sizeof(credentials));
                if (err == ESP_OK) {
                    err = nvs_commit(s_store);
                }
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "Could not save Wi-Fi settings: %s", esp_err_to_name(err));
                }
            }
            if (setup) {
                httpd_stop(s_portal);
                s_portal = NULL;
                ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_STA));
            }
            setup = testing = false;
            retry_saved = true;
            since = last_retry = now;
            s_state = WIFI_VIEW_READY;
        } else if (testing && now - since >= pdMS_TO_TICKS(25000)) {
            esp_wifi_disconnect();
            testing = false;
            s_state = WIFI_VIEW_SETUP_FAILED;
        } else if (retry_saved || testing) {
            if (!setup) {
                s_state = now - since >= pdMS_TO_TICKS(20000) ?
                          WIFI_VIEW_OFFLINE : WIFI_VIEW_CONNECTING;
            }
            if (now - last_retry >= pdMS_TO_TICKS(8000)) {
                esp_wifi_connect();
                last_retry = now;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

esp_err_t monitor_wifi_start(void)
{
    s_flags = xEventGroupCreate();
    s_setup_queue = xQueueCreate(1, sizeof(wifi_config_t));
    ESP_RETURN_ON_FALSE(s_flags && s_setup_queue, ESP_ERR_NO_MEM, TAG, "allocate Wi-Fi state");
    ESP_RETURN_ON_ERROR(nvs_open("monitor_wifi", NVS_READWRITE, &s_store), TAG, "open Wi-Fi settings");
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "initialize network stack");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "start event loop");
    ESP_RETURN_ON_FALSE(esp_netif_create_default_wifi_sta(), ESP_ERR_NO_MEM, TAG, "create station");
    s_ap_netif = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(s_ap_netif, ESP_ERR_NO_MEM, TAG, "create setup interface");
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&config), TAG, "initialize Wi-Fi");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                                  wifi_event, NULL), TAG, "watch Wi-Fi");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                                  wifi_event, NULL), TAG, "watch addresses");
    uint8_t mac[6];
    ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP), TAG, "read device ID");
    snprintf(s_ap_name, sizeof(s_ap_name), "BOX2-Setup-%02X%02X", mac[4], mac[5]);
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "enable station");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "start Wi-Fi");
    snprintf(s_ap_password, sizeof(s_ap_password), "%08lX", (unsigned long)esp_random());
    ESP_RETURN_ON_FALSE(xTaskCreate(wifi_task, "monitor_wifi", 4608, NULL, 5, NULL) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "start Wi-Fi worker");
    return ESP_OK;
}
