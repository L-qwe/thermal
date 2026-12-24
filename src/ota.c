#include "app.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_rom_md5.h"

static ota_spec_t update;
atomic_bool ota_active;

const char *ota_state(const char *phase) {
    if (!strcmp(phase, "idle") || !strcmp(phase, "queued")) {
        return phase;
    }
    return !strcmp(phase, "connecting") || !strcmp(phase, "downloading") ||
           !strcmp(phase, "verifying") || !strcmp(phase, "restarting") ? "running" : "failed";
}

static void progress(const char *phase, int percent) {
    lock();
    strlcpy(status.ota, phase, sizeof status.ota);
    status.progress = percent;
    unlock();
}
static void download(void *arg) {
    esp_http_client_config_t opts = {.url = update.url,
                                     .timeout_ms = 10000,
                                     .disable_auto_redirect = true,
                                     .buffer_size = 4096};
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    esp_http_client_handle_t http = esp_http_client_init(&opts);
    esp_ota_handle_t handle = 0;
    uint8_t *buf = malloc(4096);
    const char *err = "download_failed";
    progress("connecting", 0);
    if (!part || !http || !buf || esp_http_client_open(http, 0) != ESP_OK) {
        goto done;
    }
    esp_http_client_set_timeout_ms(http, 30000);
    int64_t size = esp_http_client_fetch_headers(http);
    if (esp_http_client_get_status_code(http) != 200) {
        goto done;
    }
    err = "size_mismatch";
    if (size <= 0 || size > part->size || (update.size && size != update.size)) {
        goto done;
    }
    err = "partition_error";
    if (esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
        goto done;
    }
    md5_context_t ctx;
    esp_rom_md5_init(&ctx);
    for (int n = 0; n < size;) {
        int count = esp_http_client_read(http, (char *)buf, size - n < 4096 ? (int)size - n : 4096);
        err = "incomplete";
        if (count <= 0 || count > size - n) {
            goto done;
        }
        err = "invalid_image";
        if (esp_ota_write(handle, buf, count) != ESP_OK) {
            goto done;
        }
        esp_rom_md5_update(&ctx, buf, count);
        n += count;
        progress("downloading", n * 100 / size);
    }
    uint8_t digest[16];
    char hex[33];
    esp_rom_md5_final(digest, &ctx);
    for (int i = 0; i < 16; i++) {
        snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    }
    err = "md5_mismatch";
    if (update.md5[0] && strcasecmp(hex, update.md5)) {
        goto done;
    }
    progress("verifying", 100);
    esp_err_t rc = esp_ota_end(handle);
    handle = 0;
    err = "invalid_image";
    if (rc != ESP_OK) {
        goto done;
    }
    esp_app_desc_t app;
    err = "wrong_project";
    if (esp_ota_get_partition_description(part, &app) != ESP_OK ||
        strncmp(app.project_name, esp_app_get_description()->project_name, sizeof app.project_name)) {
        goto done;
    }
    err = "partition_error";
    if (esp_ota_set_boot_partition(part) == ESP_OK) {
        err = NULL;
    }
done:
    if (handle) {
        esp_ota_abort(handle);
    }
    if (http) {
        esp_http_client_cleanup(http);
    }
    free(buf);
    if (err) {
        progress(err, 0);
        lock();
        history->state = WARMING;
        history->count = 0;
        ota_active = false;
        unlock();
        xSemaphoreGive(maintenance);
    } else {
        progress("restarting", 100);
        delay_ms(500); // restart_later adds another 1500 ms for the final progress report.
        restart_later();
    }
    vTaskDelete(NULL);
}
const char *start_ota_locked(const ota_spec_t *spec, const char *request_id) {
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || spec->size > part->size) {
        return "invalid_file_size";
    }
    if (!status.wifi) {
        return "wifi_not_connected";
    }
    update = *spec;
    status.progress = 0;
    strcpy(status.ota, "queued");
    status.ota_id[0] = 0;
    if (xTaskCreate(download, "ota", 9216, NULL, 4, NULL) != pdPASS) {
        strcpy(status.ota, "no_memory");
        return "no_memory";
    }
    ota_active = true;
    history->state = PAUSED;
    strlcpy(status.ota_id, request_id, sizeof status.ota_id);
    return NULL;
}
