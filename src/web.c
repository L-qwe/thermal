#include "app.h"
#include "esp_http_server.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

extern const char index_html[] asm("_binary_index_html_start");
extern const char measure_html[] asm("_binary_measure_html_start");
// HTTP keeps its own last result. Both transports share the area cache under lock.
static result_t last_http;
region_cache_t regions;
#define GET(o, k) cJSON_GetObjectItemCaseSensitive(o, k)
#define STR(k, v) cJSON_AddStringToObject(o, k, v)
#define NUM(k, v) cJSON_AddNumberToObject(o, k, v)
#define BOOL(k, v) cJSON_AddBoolToObject(o, k, v)

cJSON *device_info(void) {
    lock();
    status_t st = status;
    unlock();
    cJSON *o = cJSON_CreateObject();
    STR("mac_address", mac);
    STR("firmware_version", version());
    STR("firmware_type", "Thermal 热成像终端");
    STR("ble_name", ble_name);
    STR("wifi_ssid", st.ssid);
    STR("wifi_ip", st.ip);
    NUM("wifi_port", 80);
    STR("wifi_status", st.wifi ? "connected" : "disconnected");
    BOOL("wifi_connected", st.wifi);
    BOOL("mqtt_connected", st.mqtt);
    STR("ap_ssid", cfg.ap);
    return o;
}

static void area_stats(cJSON *o, const result_t *r) {
    NUM("valid_pixels", r->valid_pixels);
    NUM("total_pixels", r->total_pixels);
    if (r->avg_valid) {
        NUM("avg_c", r->avg_centi / 100.0);
    }
    if (r->max_valid) {
        NUM("max_c", r->max_centi / 100.0);
        NUM("max_x", r->max_index % WIDTH);
        NUM("max_y", r->max_index / WIDTH);
    }
    if (r->min_valid) {
        NUM("min_c", r->min_centi / 100.0);
        NUM("min_x", r->min_index % WIDTH);
        NUM("min_y", r->min_index / WIDTH);
    }
    if (r->has_mask) {
        char hex[MASK_HEX + 1];
        encode_mask(r->mask, hex);
        STR("mask", hex);
    }
}

static cJSON *snapshot(void) {
    cJSON *o = device_info();
    lock();
    int64_t now = ms();
    status_t st = status;
    region_cache_t cache = regions;
    bool sync = clock_valid(history, now);
    sensor_state_t sensor = history->state;
    const frame_t *f = &history->frames[history->head];
    int64_t age = f->seq ? now - f->mono : -1;
    uint32_t seq = f->seq;
    unlock();
    STR("device_id", cfg.device);
    STR("name", cfg.name);
    STR("boot_id", boot);
    STR("sensor_state", sensor_text(sensor));
    BOOL("clock_synced", sync);
    NUM("frame_seq", seq);
    NUM("age_ms", age);
    NUM("uptime_s", now / 1000);
    const profile_t *p = active_profile();
    if (p) {
        STR("profile_name", p->name);
        NUM("warmup_left", p->warmup > now / 1000 ? p->warmup - now / 1000 : 0);
    }
    NUM("pairing_s", st.pairing_until > now ? (st.pairing_until - now) / 1000 : 0);
    STR("phase", st.phase);
    STR("error", st.error);
    STR("ota", st.ota);
    STR("ota_state", ota_state(st.ota));
    NUM("progress", st.progress);
    NUM("req_ok", st.ok);
    NUM("req_bad", st.bad);
    NUM("req_dup", st.duplicate);
    NUM("req_expired", st.expired);
    NUM("frame_drop", drops);
    NUM("missed", missed);
    NUM("rx_drop", rx_drop);
    NUM("pub_drop", pub_drop);
    bool from_http = last_http.seq && last_http.measured >= st.result.measured;
    if (from_http) {
        st.result = last_http;
    }
    if (st.result.seq) {
        STR("result_source", from_http ? "HTTP" : "MQTT");
        NUM("x", st.result.x);
        NUM("y", st.result.y);
        STR("mode", measure_mode_name(st.result.mode));
        NUM("temperature_c", st.result.centi / 100.0);
        NUM("raw_temperature_c", st.result.raw_centi / 100.0);
        if (st.result.mode != MEASURE_POINT) {
            NUM("x2", st.result.x2);
            NUM("y2", st.result.y2);
            area_stats(o, &st.result);
        }
        NUM("measured_seq", st.result.seq);
        NUM("result_age_ms", now - st.result.measured);
    }
    cJSON *list = cJSON_AddArrayToObject(o, "regions");
    for (int i = 0; i < cache.count; i++) {
        const result_t *e = &cache.items[i];
        if (!region_visible(e, now)) {
            continue;
        }
        cJSON *item = cJSON_CreateObject();
        area_stats(item, e);
        cJSON_AddNumberToObject(item, "age_ms", now - e->measured);
        if (!e->has_mask) {
            cJSON_AddNumberToObject(item, "x", e->x);
            cJSON_AddNumberToObject(item, "y", e->y);
            cJSON_AddNumberToObject(item, "x2", e->x2);
            cJSON_AddNumberToObject(item, "y2", e->y2);
        }
        cJSON_AddItemToArray(list, item);
    }
    return o;
}

// One field list for reading and partial updates. Never return stored passwords.
#define STRINGS(X)                                                                                           \
    X(device) X(name) X(ap) X(host) X(user) X(ntp) X(calibration) X(ip) X(gateway) X(mask) X(dns)            \
    X(pub_topic) X(sub_topic)
#define BOOLEANS(X) X(flip_x) X(flip_y) X(pattern) X(fixed_ip)
#define NUMBERS(X) X(low) X(high) X(brightness) X(port) X(web_rotation) X(lcd_rotation) X(active_profile)

static cJSON *settings(void) {
    cJSON *o = cJSON_CreateObject();
#define S(f) STR(#f, cfg.f);
#define B(f) BOOL(#f, cfg.f);
#define N(f) NUM(#f, cfg.f);
    STRINGS(S)
    BOOLEANS(B)
    NUMBERS(N)
#undef S
#undef B
#undef N
    BOOL("has_password", *cfg.password);
    STR("boot_id", boot);
    for (int i = 0; i < PROFILE_COUNT; i++) {
        profile_settings(o, &cfg.profiles[i], i + 1);
    }
    STR("mac_address", mac);
    return o;
}
static bool ipv4(const char *str) {
    struct in_addr addr;
    return inet_pton(AF_INET, str, &addr) == 1 && addr.s_addr != 0;
}
static bool apply(config_t *c, cJSON *o) {
    cJSON *v;
    cJSON_ArrayForEach(v, o) {
        const char *k = v->string;
#define S(f)                                                                                                 \
    if (!strcmp(k, #f)) {                                                                                    \
        if (!cJSON_IsString(v) || strlen(v->valuestring) >= sizeof c->f)                                     \
            return false;                                                                                    \
        strcpy(c->f, v->valuestring);                                                                        \
        continue;                                                                                            \
    }
#define B(f)                                                                                                 \
    if (!strcmp(k, #f)) {                                                                                    \
        if (!cJSON_IsBool(v))                                                                                \
            return false;                                                                                    \
        c->f = cJSON_IsTrue(v);                                                                              \
        continue;                                                                                            \
    }
#define N(f)                                                                                                 \
    if (!strcmp(k, #f)) {                                                                                    \
        if (!cJSON_IsNumber(v) || v->valuedouble != v->valueint)                                             \
            return false;                                                                                    \
        c->f = v->valueint;                                                                                  \
        continue;                                                                                            \
    }
        STRINGS(S)
        BOOLEANS(B)
        NUMBERS(N) S(password)
#undef S
#undef B
#undef N
        if (!profile_update(c->profiles, v)) {
            return false;
        }
    }
    if (c->fixed_ip && (!ipv4(c->ip) || !ipv4(c->gateway) || !ipv4(c->mask) || !ipv4(c->dns))) {
        return false;
    }
    char path[TOPIC_SIZE];
    return c->active_profile >= 0 && c->active_profile <= PROFILE_COUNT &&
           c->web_rotation >= 0 && c->web_rotation <= 270 && c->web_rotation % 90 == 0 &&
           c->lcd_rotation >= 0 && c->lcd_rotation <= 270 && c->lcd_rotation % 90 == 0 &&
           valid_device(c->device) && expand_topic(path, c->pub_topic, mac) &&
           expand_topic(path, c->sub_topic, mac) && *c->name && *c->ap && *c->ntp &&
           !strpbrk(c->host, " /:@\n\r\t") && !strpbrk(c->ntp, " /:@\n\r\t") && c->port > 0 &&
           c->port <= 65535 && c->low >= -100 && c->high <= 600 && c->low < c->high && c->brightness >= 1 &&
           c->brightness <= 100;
}
static esp_err_t json(httpd_req_t *req, cJSON *o) {
    char *body = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!body) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t rc = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return rc;
}
static esp_err_t result(httpd_req_t *req, const char *code, const char *error) {
    httpd_resp_set_status(req, code);
    cJSON *o = cJSON_CreateObject();
    BOOL("success", !error);
    if (error) {
        STR("error", error);
    }
    return json(req, o);
}

static esp_err_t get_frame(httpd_req_t *req, const char *query) {
    char previous[11] = "", seq[11], timestamp[21], age[21];
    bool conditional = httpd_req_get_hdr_value_str(req, "X-Frame-Seq", previous, sizeof previous) == ESP_OK;
    lock();
    frame_t f = history->frames[history->head];
    sensor_state_t state = history->state;
    unlock();

    // Keep metadata and pixels from the same snapshot. Never wait for a frame on the HTTP task.
    snprintf(seq, sizeof seq, "%" PRIu32, f.seq);
    snprintf(timestamp, sizeof timestamp, "%" PRId64, f.mono);
    int64_t now = ms();
    snprintf(age, sizeof age, "%" PRId64, f.seq ? now - f.mono : -1);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Sensor-State", sensor_text(state));
    httpd_resp_set_hdr(req, "X-Frame-Seq", seq);
    httpd_resp_set_hdr(req, "X-Frame-Ms", timestamp);
    httpd_resp_set_hdr(req, "X-Frame-Age-Ms", age);
    httpd_resp_set_hdr(req, "X-Boot-Id", boot);
    if (query) {
        char body[RESPONSE];
        int code = http_measure(query, &f, state, now, body, &last_http);
        if (code == 200) {
            lock();
            cache_region(&regions, &last_http);
            unlock();
        }
        httpd_resp_set_type(req, "application/json");
        if (code != 200) {
            httpd_resp_set_status(req, code == 400 ? "400 Bad Request" :
                                       code == 422 ? "422 Unprocessable Entity" : "503 Service Unavailable");
        }
        return httpd_resp_sendstr(req, body);
    }
    httpd_resp_set_type(req, "application/octet-stream");
    if (!f.seq || (conditional && !strcmp(previous, seq))) {
        if (f.seq) {
            httpd_resp_set_status(req, "204 No Content");
        }
        return httpd_resp_send(req, NULL, 0);
    }
    // 768 signed little-endian Q50 values and a 96-byte validity map.
    return httpd_resp_send(req, (char *)&f.q50, sizeof f.q50 + sizeof f.valid);
}

static esp_err_t get(httpd_req_t *req) {
    const char *path = req->uri;
    if (!strcmp(path, "/") || !strcmp(path, "/api/measure")) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_sendstr(req, path[1] ? measure_html : index_html);
    }
    if (!strncmp(path, "/api/measure?", sizeof("/api/measure?") - 1)) {
        return get_frame(req, path + sizeof("/api/measure?") - 1);
    }
    if (!strcmp(path, "/api/device-info")) {
        return json(req, device_info());
    }
    if (!strcmp(path, "/api/status") || !strcmp(path, "/api/wifi/status")) {
        return json(req, snapshot());
    }
    if (!strcmp(path, "/api/config")) {
        return json(req, settings());
    }
    if (!strcmp(path, "/api/wifi/scan?start=1") && !portal_scan_start()) {
        return result(req, "409 Conflict", "scan_busy");
    }
    if (!strncmp(path, "/api/wifi/scan", 14)) {
        return json(req, scan_results());
    }
    if (!strcmp(path, "/api/frame")) {
        return get_frame(req, NULL);
    }
    if (!strncmp(path, "/api/", 5)) {
        return httpd_resp_send_404(req);
    }
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_sendstr(req, "");
}
static esp_err_t update_settings(httpd_req_t *req, cJSON *o) {
    if (!xSemaphoreTake(maintenance, 0)) {
        if (!strcmp(req->uri, "/api/ota")) {
            return result(req, "400 Bad Request", "device_busy");
        }
        return result(req, "409 Conflict", "busy");
    }
    const char *code = "200 OK", *err = NULL;
    if (!strcmp(req->uri, "/api/config")) {
        config_t *c = malloc(sizeof *c);
        if (c) {
            *c = cfg;
        }
        if (!c || !apply(c, o)) {
            code = "400 Bad Request";
            err = "invalid_config";
        } else if (!save_blob(CONFIG_STORAGE_KEY, c, sizeof *c)) {
            code = "500 Internal Server Error";
            err = "storage_failed";
        }
        free(c);
    } else if (!strcmp(req->uri, "/api/ota")) {
        ota_spec_t spec;
        err = parse_ota(o, &spec);
        if (!err) {
            lock();
            err = start_ota_locked(&spec, "");
            unlock();
        }
        if (!err) {
            return result(req, "202 Accepted", NULL);
        }
        code = "400 Bad Request";
    } else if (strcmp(req->uri, "/api/reboot")) {
        code = "404 Not Found";
        err = "unknown_route";
    }
    if (err) {
        xSemaphoreGive(maintenance);
    } else {
        restart_later();
    }
    return result(req, code, err);
}
static esp_err_t post(httpd_req_t *req) {
    if (req->content_len > 10000) {
        return result(req, "413 Payload Too Large", "too_large");
    }
    char *body = calloc(1, req->content_len + 1);
    if (!body) {
        return httpd_resp_send_500(req);
    }
    for (size_t n = 0; n < req->content_len;) {
        int got = httpd_req_recv(req, body + n, req->content_len - n);
        if (got <= 0) {
            free(body);
            return ESP_FAIL;
        }
        n += got;
    }
    // Configuration, OTA and Wi-Fi accept flat JSON objects only.
    bool flat = !memchr(body, 0, req->content_len) && !strstr(body, "\\u0000");
    bool quoted = false;
    int braces = 0;
    for (int i = 0; body[i]; i++) {
        if (quoted && body[i] == '\\' && body[i + 1]) {
            i++;
            continue;
        }
        if (body[i] == '"') {
            quoted = !quoted;
        }
        if (!quoted && (body[i] == '[' || (body[i] == '{' && ++braces > 1))) {
            flat = false;
        }
    }
    // The MQTT parser uses the same cJSON error state.
    lock();
    cJSON *o = flat ? cJSON_ParseWithOpts(body, NULL, true) : NULL;
    unlock();
    free(body);
    cJSON *v;
    if (cJSON_IsObject(o)) {
        cJSON_ArrayForEach(v, o) if (GET(o, v->string) != v) flat = false;
    }
    esp_err_t rc;
    if (!flat || !cJSON_IsObject(o)) {
        rc = result(req, "400 Bad Request", "invalid_json");
    } else if (!strcmp(req->uri, "/api/wifi/connect")) {
        const char *ssid = cJSON_GetStringValue(GET(o, "ssid")),
                   *pass = cJSON_GetStringValue(GET(o, "password"));
        if (!ssid || !*ssid || strlen(ssid) > 32 || !pass || strlen(pass) > 64) {
            rc = result(req, "400 Bad Request", "invalid_credentials");
        } else {
            credentials_t credentials = {0};
            strcpy(credentials.ssid, ssid);
            strcpy(credentials.password, pass);
            rc = provision(&credentials, false) ? result(req, "202 Accepted", NULL)
                                                : result(req, "409 Conflict", "busy");
        }
    } else {
        rc = update_settings(req, o);
    }
    cJSON_Delete(o);
    return rc;
}

void web_start(void) {
    httpd_config_t opts = HTTPD_DEFAULT_CONFIG();
    opts.uri_match_fn = httpd_uri_match_wildcard;
    opts.stack_size = 11264;
    opts.lru_purge_enable = true;
    httpd_handle_t server;
    ESP_ERROR_CHECK(httpd_start(&server, &opts));
    httpd_uri_t read = {.uri = "/*", .method = HTTP_GET, .handler = get};
    httpd_uri_t write = {.uri = "/api/*", .method = HTTP_POST, .handler = post};
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &read));
    ESP_ERROR_CHECK(httpd_register_uri_handler(server, &write));
}
