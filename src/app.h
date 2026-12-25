#pragma once
#include "thermal.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include "cJSON.h"

#define CONFIG_STORAGE_KEY "config_v6"

typedef struct {
    char device[33], name[49], ap[33];
    char host[128], user[65], password[129], ntp[128];
    char calibration[49], ip[16], gateway[16], mask[16], dns[16];
    int port, low, high, brightness;
    bool flip_x, flip_y, pattern, fixed_ip;
    char pub_topic[TOPIC_SIZE], sub_topic[TOPIC_SIZE];
    int web_rotation, lcd_rotation;
    int active_profile;
    profile_t profiles[PROFILE_COUNT];
} config_t;
typedef struct {
    char ssid[33], password[65];
} credentials_t;
typedef struct {
    char ssid[33], ip[16], phase[20], error[36], ota[40], ota_id[65];
    bool wifi, mqtt, scanning;
    int progress, rssi;
    int64_t pairing_until;
    result_t result;
    uint32_t ok, bad, duplicate, expired;
} status_t;
extern config_t cfg;
static inline const profile_t *active_profile(void) {
    return cfg.active_profile ? &cfg.profiles[cfg.active_profile - 1] : NULL;
}
extern char mac[18], ble_name[24], boot[17];
extern history_t *history;
extern status_t status;
extern SemaphoreHandle_t mutex, maintenance;
extern atomic_uint drops, missed, reconnects, pub_drop, rx_drop;
extern atomic_int last_i2c;
extern atomic_bool ota_active;
static inline int64_t ms(void) {
    return esp_timer_get_time() / 1000;
}
static inline void lock(void) {
    xSemaphoreTake(mutex, portMAX_DELAY);
}
static inline void unlock(void) {
    xSemaphoreGive(mutex);
}
static inline const char *sensor_text(sensor_state_t st) {
    return st == READY ? "ready" : st == FAULT ? "fault" : st == PAUSED ? "paused" : "warming_up";
}
static inline const char *version(void) {
    return esp_app_get_description()->version;
}
static inline void delay_ms(unsigned t) {
    vTaskDelay(pdMS_TO_TICKS(t));
}
static inline void task(TaskFunction_t fn, const char *name, int stack, int priority) {
    if (xTaskCreate(fn, name, stack, NULL, priority, NULL) != pdPASS) {
        ESP_LOGE("app", "task unavailable: %s", name);
    }
}
bool save_blob(const char *key, const void *data, size_t size);
bool load_blob(const char *key, void *data, size_t size);
void init_config(void);
void restart_later(void);
void sensor_task(void *);
void lcd_task(void *);
void mqtt_task(void *);
void wifi_start(void);
void web_start(void);
void ble_start(void);
void ble_notify(const char *state);
bool provision(const credentials_t *creds, bool ble);
bool portal_scan_start(void);
cJSON *scan_results(void);
cJSON *device_info(void);
extern region_cache_t regions; // Protected by the status mutex.
// Call while holding the status mutex and the maintenance semaphore.
const char *start_ota_locked(const ota_spec_t *spec, const char *request_id);
const char *ota_state(const char *phase);
