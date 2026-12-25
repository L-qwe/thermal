#include "app.h"
#include "board.h"
#include "nvs_flash.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "driver/gpio.h"

config_t cfg;
status_t status = {.phase = "idle", .ota = "idle"};
char mac[18], ble_name[24], boot[17];
history_t *history;
SemaphoreHandle_t mutex, maintenance;
atomic_uint drops, missed, reconnects, pub_drop, rx_drop;
atomic_int last_i2c;
static nvs_handle_t storage;

// The old NVS blob used a fixed layout. The unused slots are skipped during migration.
typedef struct {
    char device[33], name[49], ap[33], unused_access[129];
    char host[128], user[65], password[129], ntp[128], unused_trust[4097];
    char calibration[49], ip[16], gateway[16], mask[16], dns[16];
    int port, low, high, brightness;
    bool tls, flip_x, flip_y, pattern, fixed_ip;
} config_v1_t;

_Static_assert(sizeof(config_v1_t) == 4928, "Unexpected v1 config layout");
_Static_assert(offsetof(config_t, pub_topic) == 700, "Unexpected v2 config layout");
_Static_assert(offsetof(config_t, web_rotation) == 960, "Unexpected v4 config layout");
_Static_assert(offsetof(config_t, active_profile) == 968, "Unexpected v5 config layout");

bool save_blob(const char *key, const void *data, size_t size) {
    return nvs_set_blob(storage, key, data, size) == ESP_OK && nvs_commit(storage) == ESP_OK;
}
bool load_blob(const char *key, void *data, size_t size) {
    size_t n = size;
    return nvs_get_blob(storage, key, data, &n) == ESP_OK && n == size;
}

static bool migrate_config(void) {
    size_t size = 0;
    if (nvs_get_blob(storage, "config_v1", NULL, &size) != ESP_OK || size != sizeof(config_v1_t)) {
        return false;
    }
    config_v1_t *old = malloc(size);
    ESP_ERROR_CHECK(old ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(nvs_get_blob(storage, "config_v1", old, &size));
#define COPY(field) memcpy(cfg.field, old->field, sizeof cfg.field)
    COPY(device);
    COPY(name);
    COPY(ap);
    COPY(host);
    COPY(user);
    COPY(password);
    COPY(ntp);
    COPY(calibration);
    COPY(ip);
    COPY(gateway);
    COPY(mask);
    COPY(dns);
#undef COPY
    cfg.port = old->tls && old->port == 8883 ? 1883 : old->port;
    cfg.low = old->low;
    cfg.high = old->high;
    cfg.brightness = old->brightness;
    cfg.flip_x = old->flip_x;
    cfg.flip_y = old->flip_y;
    cfg.pattern = old->pattern;
    cfg.fixed_ip = old->fixed_ip;
    free(old);
    return true;
}

void init_config(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("thermal", NVS_READWRITE, &storage));
    uint8_t addr[6];
    ESP_ERROR_CHECK(esp_read_mac(addr, ESP_MAC_WIFI_STA));
    snprintf(mac, sizeof mac, MACSTR, MAC2STR(addr));
    for (char *p = mac; *p; p++) {
        if (*p >= 'a' && *p <= 'f') {
            *p -= 32;
        }
    }
    snprintf(ble_name, sizeof ble_name, "Thermal_%02X%02X%02X%02X%02X%02X", MAC2STR(addr));
    snprintf(boot, sizeof boot, "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random());
    bool saved = load_blob(CONFIG_STORAGE_KEY, &cfg, sizeof cfg);
    if (!saved && !load_blob("config_v5", &cfg, offsetof(config_t, active_profile))) {
        size_t old_size = offsetof(config_t, web_rotation);
        bool v4 = load_blob("config_v4", &cfg, old_size);
        bool v3 = !v4 && load_blob("config_v3", &cfg, old_size);
        if (!v4 && !v3 && !load_blob("config_v2", &cfg, offsetof(config_t, pub_topic)) && !migrate_config()) {
            cfg = (config_t){.port = 1883,
                             .brightness = 30,
                             .low = 20,
                             .high = 80,
                             .ntp = "pool.ntp.org",
                             .name = "热成像终端"};
            snprintf(cfg.device, sizeof cfg.device, "thermal-%02x%02x%02x%02x%02x%02x", MAC2STR(addr));
            snprintf(cfg.ap, sizeof cfg.ap, "Thermal_%02X%02X%02X", addr[3], addr[4], addr[5]);
        }
        if (!v4) {
            migrate_topics(cfg.device, cfg.pub_topic, cfg.sub_topic, v3);
        }
        cfg.web_rotation = cfg.lcd_rotation = 0;
    }
    if (!saved) {
        cfg.active_profile = 0;
        for (int i = 0; i < PROFILE_COUNT; i++) {
            profile_defaults(&cfg.profiles[i], i + 1);
        }
        saved = save_blob(CONFIG_STORAGE_KEY, &cfg, sizeof cfg);
        if (!saved) {
            ESP_LOGE("app", "config save failed");
        }
    }
    if (saved) {
        const char *old_keys[] = {"config_v1", "config_v2", "config_v3"};
        for (size_t i = 0; i < sizeof old_keys / sizeof old_keys[0]; i++) {
            esp_err_t err = nvs_erase_key(storage, old_keys[i]);
            if (err == ESP_OK) {
                err = nvs_commit(storage);
            }
            if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
                ESP_LOGE("app", "old config removal failed: %s", esp_err_to_name(err));
            }
        }
    }
    credentials_t creds;
    if (!load_blob("wifi_v1", &creds, sizeof creds)) {
        status.pairing_until = ms() + 180000;
    }
}
static atomic_uint restart_at;
void restart_later(void) {
    restart_at = (unsigned)ms() + 1500;
}
void app_main(void) {
    mutex = xSemaphoreCreateMutex();
    maintenance = xSemaphoreCreateBinary();
    if (!mutex || !maintenance) {
        abort();
    }
    xSemaphoreGive(maintenance);
    init_config();
    ESP_LOGI("app", "thermal %s reset=%d PSRAM=%u", version(), esp_reset_reason(),
             (unsigned)esp_psram_get_size());
    history = heap_caps_calloc(1, sizeof *history, MALLOC_CAP_SPIRAM);
    if (!history) {
        abort();
    }
    gpio_set_direction(PIN_BOOT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(PIN_BOOT, GPIO_PULLUP_ONLY);
    // Install the RGB interrupts and render on the same core, away from Wi-Fi on CPU0.
    if (xTaskCreatePinnedToCore(lcd_task, "lcd", 6144, NULL, 4, NULL, portNUM_PROCESSORS - 1) != pdPASS) {
        ESP_LOGE("app", "task unavailable: lcd");
    }
    delay_ms(100);
    task(sensor_task, "mlx", 5120, 9);
    wifi_start();
    web_start();
    ble_start();
    task(mqtt_task, "publish", 6144, 5);
    int held = 0;
    int64_t at = ms();
    uint32_t seq = 0;
    for (;;) {
        delay_ms(100);
        unsigned target = restart_at;
        if (target && (int32_t)((unsigned)ms() - target) >= 0) {
            esp_restart();
        }
        if (gpio_get_level(PIN_BOOT)) {
            held = 0;
        } else if (++held == 20) {
            lock();
            status.pairing_until = ms() + 180000;
            unlock();
        }
        if (ms() - at < 15000) {
            continue;
        }
        lock();
        status_t st = status;
        frame_t *latest = &history->frames[history->head];
        uint32_t current = latest->seq;
        int age = current ? (int)(ms() - latest->mono) : -1;
        unlock();
        int hz10 = (current - seq) * 10000 / (ms() - at);
        ESP_LOGI("app",
                 "seq=%u hz=%d.%d age=%d i2c=%d drop=%u missed=%u connects=%u ok=%u bad=%u expired=%u dup=%u "
                 "rx_drop=%u pub_drop=%u heap=%u psram=%u",
                 (unsigned)current, hz10 / 10, hz10 % 10, age, last_i2c, drops, missed, reconnects,
                 (unsigned)st.ok, (unsigned)st.bad, (unsigned)st.expired, (unsigned)st.duplicate, rx_drop,
                 pub_drop, (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
        at = ms();
        seq = current;
    }
}
