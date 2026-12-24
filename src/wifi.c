#include "app.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static QueueHandle_t jobs;
static esp_netif_t *sta;
static wifi_ap_record_t networks[16];
static uint16_t count;
static atomic_bool disconnected = true;
static atomic_int reason;
static bool ntp_started;

static void adjusted(struct timeval *tv) {
    if (tv->tv_sec < 1700000000) {
        return;
    }
    lock();
    sync_clock(history, ms(), (int64_t)tv->tv_sec * 1000 + tv->tv_usec / 1000);
    unlock();
}

static void wifi_event(void *ctx, esp_event_base_t base, int32_t id, void *data) {
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
            return;
        }
        ip_event_got_ip_t *got = data;
        lock();
        status.wifi = true;
        status.rssi = ap.rssi;
        snprintf(status.ip, sizeof status.ip, IPSTR, IP2STR(&got->ip_info.ip));
        strlcpy(status.ssid, (char *)ap.ssid, sizeof status.ssid);
        unlock();
        if (!ntp_started) {
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, cfg.ntp);
            esp_sntp_set_time_sync_notification_cb(adjusted);
            esp_sntp_init();
            ntp_started = true;
        } else {
            esp_sntp_restart();
        }
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        lock();
        status.wifi = false;
        status.mqtt = false;
        status.ip[0] = status.ssid[0] = 0;
        unlock();
        disconnected = true;
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
        disconnected = false;
    } else if (id == WIFI_EVENT_SCAN_DONE) {
        lock();
        count = 16;
        if (esp_wifi_scan_get_ap_records(&count, networks) != ESP_OK) {
            count = 0;
        }
        status.scanning = false;
        unlock();
    }
}

bool portal_scan_start(void) {
    lock();
    if (status.scanning) {
        unlock();
        return true;
    }
    status.scanning = true;
    unlock();
    if (esp_wifi_scan_start(NULL, false) == ESP_OK) {
        return true;
    }
    lock();
    status.scanning = false;
    unlock();
    return false;
}
cJSON *scan_results(void) {
    cJSON *o = cJSON_CreateObject(), *a = cJSON_AddArrayToObject(o, "networks");
    lock();
    cJSON_AddBoolToObject(o, "scanning", status.scanning);
    for (int i = 0; i < count; i++) {
        if (!networks[i].ssid[0]) {
            continue;
        }
        cJSON *n = cJSON_CreateObject();
        cJSON_AddStringToObject(n, "ssid", (char *)networks[i].ssid);
        cJSON_AddNumberToObject(n, "rssi", networks[i].rssi);
        cJSON_AddBoolToObject(n, "secure", networks[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(a, n);
    }
    unlock();
    return o;
}

bool provision(const credentials_t *creds, bool ble) {
    if (!creds->ssid[0] || !jobs || !xSemaphoreTake(maintenance, 0)) {
        return false;
    }
    lock();
    bool allowed = !ble || ms() < status.pairing_until;
    if (allowed) {
        strcpy(status.phase, "queued");
        status.error[0] = 0;
        allowed = xQueueSend(jobs, creds, 0) == pdTRUE;
    }
    unlock();
    if (!allowed) {
        xSemaphoreGive(maintenance);
    }
    return allowed;
}

static void phase(const char *state, const char *err) {
    lock();
    strlcpy(status.phase, state, sizeof status.phase);
    strlcpy(status.error, err, sizeof status.error);
    unlock();
}

static bool connect_to(const credentials_t *creds) {
    phase("disconnecting", "");
    esp_wifi_disconnect();
    int64_t start = ms();
    while (!disconnected && ms() - start < 3000) {
        delay_ms(40);
    }
    if (!disconnected) {
        phase("failed", "TIMEOUT");
        return false;
    }
    wifi_config_t wc = {0};
    memcpy(wc.sta.ssid, creds->ssid, strlen(creds->ssid));
    memcpy(wc.sta.password, creds->password, strlen(creds->password));
    reason = 0;
    phase("connecting", "");
    if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK || esp_wifi_connect() != ESP_OK) {
        phase("failed", "CONNECT_FAILED");
        return false;
    }
    while (ms() - start < 30000) {
        delay_ms(100);
        lock();
        bool ready = status.wifi && !strcmp(status.ssid, creds->ssid);
        unlock();
        if (ready) {
            phase("connected", "");
            return true;
        }
        if (reason) {
            break;
        }
        if (uxQueueMessagesWaiting(jobs)) {
            return false;
        }
    }
    phase("failed", reason == WIFI_REASON_NO_AP_FOUND ? "SSID_NOT_FOUND"
                    : reason                          ? "CONNECT_FAILED"
                                                      : "TIMEOUT");
    return false;
}

static void manager(void *arg) {
    credentials_t active = {0}, incoming;
    load_blob("wifi_v1", &active, sizeof active);
    int backoff = 15;
    int64_t retry = 0;
    for (;;) {
        bool manual = xQueueReceive(jobs, &incoming, pdMS_TO_TICKS(200)) == pdTRUE;
        lock();
        bool wifi = status.wifi, scan = status.scanning;
        unlock();
        if (manual) {
            ble_notify("CONNECTING");
            delay_ms(180);
            if (!save_blob("wifi_v1", &incoming, sizeof incoming)) {
                phase("failed", "STORAGE_FAILED");
                ble_notify("FAILED,CONNECT_FAILED");
                xSemaphoreGive(maintenance);
                continue;
            }
            active = incoming;
            backoff = 15;
        } else if (wifi) {
            backoff = 15;
            retry = 0;
            continue;
        } else if (!active.ssid[0] || ms() < retry || scan) {
            continue;
        }
        bool ok = connect_to(&active);
        if (ok) {
            backoff = 15;
            retry = 0;
        } else {
            retry = ms() + backoff * 1000;
            backoff = backoff < 60 ? backoff * 2 : 60;
        }
        if (manual) {
            char msg[64];
            lock();
            snprintf(msg, sizeof msg, "%s,%s", ok ? "CONNECTED" : "FAILED", ok ? status.ip : status.error);
            if (ok) {
                status.pairing_until = 0;
            }
            unlock();
            ble_notify(msg);
            xSemaphoreGive(maintenance);
        }
    }
}

// Answer A queries only on the AP address. Ignore malformed and compressed names.
static void dns_task(void *arg) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = {
        .sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = inet_addr("192.168.4.1")};
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        if (fd >= 0) {
            close(fd);
        }
        vTaskDelete(NULL);
        return;
    }
    uint8_t b[528];
    for (;;) {
        struct sockaddr_in from;
        socklen_t size = sizeof from;
        int n = recvfrom(fd, b, 512, 0, (struct sockaddr *)&from, &size);
        if (n < 17 || b[4] || b[5] != 1 || (b[2] & 0x80)) {
            continue;
        }
        int i = 12;
        while (i < n && b[i] && b[i] <= 63) {
            i += b[i] + 1;
        }
        if (i + 5 > n || b[i] || b[i + 1] || b[i + 2] != 1 || b[i + 3] || b[i + 4] != 1) {
            continue;
        }
        i += 5;
        b[2] = 0x81;
        b[3] = 0x80;
        memset(b + 6, 0, 6);
        b[7] = 1;
        const uint8_t answer[] = {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 15, 0, 4, 192, 168, 4, 1};
        memcpy(b + i, answer, sizeof answer);
        sendto(fd, b, i + sizeof answer, 0, (struct sockaddr *)&from, size);
    }
}

void wifi_start(void) {
    jobs = xQueueCreate(1, sizeof(credentials_t));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    sta = esp_netif_create_default_wifi_sta();
    if (cfg.fixed_ip) {
        esp_netif_ip_info_t ip = {.ip.addr = inet_addr(cfg.ip),
                                  .gw.addr = inet_addr(cfg.gateway),
                                  .netmask.addr = inet_addr(cfg.mask)};
        esp_netif_dns_info_t dns = {.ip.type = ESP_IPADDR_TYPE_V4, .ip.u_addr.ip4.addr = inet_addr(cfg.dns)};
        ESP_ERROR_CHECK(esp_netif_dhcpc_stop(sta));
        ESP_ERROR_CHECK(esp_netif_set_ip_info(sta, &ip));
        ESP_ERROR_CHECK(esp_netif_set_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns));
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t ap = {.ap = {.channel = 1, .max_connection = 4, .authmode = WIFI_AUTH_OPEN}};
    ap.ap.ssid_len = strlen(cfg.ap);
    memcpy(ap.ap.ssid, cfg.ap, ap.ap.ssid_len);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    task(manager, "wifi_cfg", 5120, 4);
    task(dns_task, "dns", 3584, 3);
}
