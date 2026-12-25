#include "thermal.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <ctype.h>
#include <time.h>

// Map the physical 32x24 MLX90642 image into the camera-aligned 32x24 landscape grid.
// Default (flip_x=false, flip_y=false) removes the horizontal mirror and rotates the
// sensor image 90 deg CW, then resamples to 32x24 so the two horizontal shoes stacked
// vertically in the visible-light camera keep the same orientation on a true 4:3
// landscape heatmap. Bilinear sampling keeps all 768 raw samples represented.
// flip_x/flip_y are optional extra mirrors on the logical grid.
static void raw_coord(int u, int v, bool flip_x, bool flip_y, float *fx, float *fy) {
    int uu = flip_x ? WIDTH - 1 - u : u;
    int vv = flip_y ? HEIGHT - 1 - v : v;
    *fx = SENSOR_W - 1 - vv * (SENSOR_W - 1) / (float)(HEIGHT - 1);
    *fy = SENSOR_H - 1 - uu * (SENSOR_H - 1) / (float)(WIDTH - 1);
}
static int raw_q50(const uint16_t *raw, int x, int y) {
    uint16_t w = raw[y * SENSOR_W + x];
    return (w & 0x8000) ? (int)w - 65536 : w;
}
void convert_frame(frame_t *f, const uint16_t *raw, bool flip_x, bool flip_y) {
    memset(f->valid, 0, sizeof(f->valid));
    for (int v = 0; v < HEIGHT; v++) {
        for (int u = 0; u < WIDTH; u++) {
            float fx, fy;
            raw_coord(u, v, flip_x, flip_y, &fx, &fy);
            int x0 = (int)fx, y0 = (int)fy;
            if (x0 < 0) x0 = 0;
            if (x0 >= SENSOR_W - 1) x0 = SENSOR_W - 2;
            if (y0 < 0) y0 = 0;
            if (y0 >= SENSOR_H - 1) y0 = SENSOR_H - 2;
            float ax = fx - x0, ay = fy - y0;
            if (ax < 0) ax = 0;
            if (ax > 1) ax = 1;
            if (ay < 0) ay = 0;
            if (ay > 1) ay = 1;
            float weights[4] = {(1 - ax) * (1 - ay), ax * (1 - ay),
                                (1 - ax) * ay, ax * ay};
            int xs[4] = {x0, x0 + 1, x0, x0 + 1};
            int ys[4] = {y0, y0, y0 + 1, y0 + 1};
            float sum = 0, wsum = 0;
            for (int k = 0; k < 4; k++) {
                if (raw[ys[k] * SENSOR_W + xs[k]] != 0xCAA6) {
                    sum += raw_q50(raw, xs[k], ys[k]) * weights[k];
                    wsum += weights[k];
                }
            }
            int i = v * WIDTH + u;
            f->q50[i] = wsum > 0.05f ? (int)(sum / wsum + (sum >= 0 ? 0.5f : -0.5f)) : 0;
            if (wsum > 0.05f) {
                f->valid[i / 8] |= 1u << (i % 8);
            }
        }
    }
}

void sensor_to_thermal(frame_t *f, const uint16_t *raw, const uint16_t defects[4], bool flip_x, bool flip_y) {
    convert_frame(f, raw, flip_x, flip_y);
    for (int k = 0; k < 4 && defects[k] != UINT16_MAX; k++) {
        unsigned index = defects[k] & 0x7fff;
        if (index >= PIXELS) {
            continue;
        }
        int xr = (int)(index % SENSOR_W), yr = (int)(index / SENSOR_W);
        for (int v = 0; v < HEIGHT; v++) {
            for (int u = 0; u < WIDTH; u++) {
                float fx, fy;
                raw_coord(u, v, flip_x, flip_y, &fx, &fy);
                int x0 = (int)fx, y0 = (int)fy;
                if (xr >= x0 && xr <= x0 + 1 && yr >= y0 && yr <= y0 + 1) {
                    int i = v * WIDTH + u;
                    f->valid[i / 8] &= ~(1u << (i % 8));
                }
            }
        }
    }
}

void push_frame(history_t *h, const frame_t *f) {
    h->head = (h->head + 1) % HISTORY;
    h->frames[h->head] = *f;
    if (h->count < HISTORY) {
        h->count++;
    }
}

bool clock_valid(const history_t *h, int64_t now) {
    return h->generation && now - h->synced_at < 7200000;
}

void sync_clock(history_t *h, int64_t mono, int64_t utc) {
    if (!clock_valid(h, mono) || llabs(utc - mono - h->offset) > 100) {
        h->generation++;
    }
    h->synced_at = mono;
    h->offset = utc - mono;
}

fragment_t fragment(packet_t *p, bool correct_topic, bool retained, int offset, int total, const char *data,
                    int len, int64_t now) {
    if (!offset) {
        p->length = 0;
        p->start = now;
        p->total = correct_topic && !retained && total <= MAX_BODY ? total : 0;
    }
    if (retained || total <= 0 || total != p->total || offset != p->length || len <= 0 ||
        len > total - offset || now - p->start > 1000 || !data) {
        p->total = 0;
        return DROPPED;
    }
    memcpy(p->data + offset, data, len);
    p->length += len;
    if (p->length != total) {
        return MORE;
    }
    p->data[total] = 0;
    p->total = 0;
    return COMPLETE;
}

static const char *const modes[] = {"point", "avg", "min", "max", "all"};

const char *measure_mode_name(measure_mode_t mode) {
    return modes[mode];
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool decode_mask(const char *hex, uint8_t mask[MASK_BYTES]) {
    if (!hex || strlen(hex) != MASK_HEX) {
        return false;
    }
    for (int i = 0; i < MASK_BYTES; i++) {
        int high = hex_digit(hex[2 * i]), low = hex_digit(hex[2 * i + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        mask[i] = (uint8_t)(high << 4 | low);
    }
    return true;
}

void encode_mask(const uint8_t mask[MASK_BYTES], char out[MASK_HEX + 1]) {
    static const char digits[] = "0123456789abcdef";
    for (int i = 0; i < MASK_BYTES; i++) {
        out[2 * i] = digits[mask[i] >> 4];
        out[2 * i + 1] = digits[mask[i] & 15];
    }
    out[MASK_HEX] = 0;
}

int mask_bounds(const uint8_t mask[MASK_BYTES], int *x, int *y, int *x2, int *y2) {
    int count = 0, left = WIDTH, top = HEIGHT, right = -1, bottom = -1;
    for (int i = 0; i < PIXELS; i++) {
        if (!(mask[i / 8] & (1u << (i % 8)))) {
            continue;
        }
        int px = i % WIDTH, py = i / WIDTH;
        if (px < left) {
            left = px;
        }
        if (px > right) {
            right = px;
        }
        if (py < top) {
            top = py;
        }
        if (py > bottom) {
            bottom = py;
        }
        count++;
    }
    if (count) {
        if (x) {
            *x = left;
        }
        if (y) {
            *y = top;
        }
        if (x2) {
            *x2 = right;
        }
        if (y2) {
            *y2 = bottom;
        }
    }
    return count;
}

static const char *set_mode(request_t *r, bool area, const char *mode) {
    r->mode = area ? MEASURE_ALL : MEASURE_POINT;
    if (!mode) {
        return NULL;
    }
    for (size_t i = 0; i < sizeof modes / sizeof modes[0]; i++) {
        if (!strcmp(modes[i], mode)) {
            r->mode = (measure_mode_t)i;
            return area == (r->mode != MEASURE_POINT) ? NULL : "BAD_REQUEST";
        }
    }
    return "UNSUPPORTED_MODE";
}

static const char *parse_mask(request_t *r, const char *hex, const char *mode) {
    if (!decode_mask(hex, r->mask) || !mask_bounds(r->mask, &r->x, &r->y, &r->x2, &r->y2)) {
        return "BAD_REQUEST";
    }
    r->has_mask = true;
    return set_mode(r, true, mode);
}

void format_centi(char dest[16], int centi) {
    int v = abs(centi);
    snprintf(dest, 16, "%s%d.%02d", centi < 0 ? "-" : "", v / 100, v % 100);
}

bool valid_device(const char *id) {
    return *id && strlen(id) <= 32 && !id[strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-")];
}

void migrate_topics(const char *device, char pub[TOPIC_SIZE], char sub[TOPIC_SIZE], bool from_v3) {
    char old[TOPIC_SIZE];
    snprintf(old, sizeof old, "thermal/v1/%s/up", device);
    if (!from_v3 || !strcmp(pub, old)) {
        strcpy(pub, DEFAULT_TOPIC);
    }
    snprintf(old, sizeof old, "thermal/v1/%s/down", device);
    if (!from_v3 || !strcmp(sub, old)) {
        strcpy(sub, DEFAULT_TOPIC);
    }
}

bool expand_topic(char out[TOPIC_SIZE], const char *pattern, const char *mac) {
    size_t len = strlen(pattern), n = 0;
    if (!len || len >= TOPIC_SIZE || pattern[0] == ' ' || pattern[len - 1] == ' ') {
        return false;
    }
    for (const char *p = pattern; *p;) {
        bool colon = !strncmp(p, "{MAC}", 5);
        if (colon || !strncmp(p, "MAC", 3)) {
            for (const char *m = mac; *m; m++) {
                if (!colon && *m == ':') {
                    continue;
                }
                if (n >= TOPIC_SIZE - 1) {
                    return false;
                }
                out[n++] = *m;
            }
            p += colon ? 5 : 3;
        } else if ((unsigned char)*p < 32 || *p == 127 || *p == '+' || *p == '#' || n >= TOPIC_SIZE - 1) {
            return false;
        } else {
            out[n++] = *p++;
        }
    }
    out[n] = 0;
    return true;
}

bool heartbeat_json(char out[RESPONSE], const char *mac, const char *name, const char *version,
                    const char *ip, int rssi, uint32_t uptime, int64_t utc_ms, uint32_t heap) {
    char key[TOPIC_SIZE], local[20] = "1970-01-01 00:00:00", fw[36];
    if (!expand_topic(key, "MAC_online", mac)) {
        return false;
    }
    if (utc_ms > 0) {
        // RS485 defaults to CST-8. Leave the UTC clock used for measurement matching alone.
        time_t seconds = utc_ms / 1000 + 8 * 3600;
        struct tm tm;
#ifdef _WIN32
        if (gmtime_s(&tm, &seconds)) {
#else
        if (!gmtime_r(&seconds, &tm)) {
#endif
            return false;
        }
        strftime(local, sizeof local, "%Y-%m-%d %H:%M:%S", &tm);
    }
    snprintf(fw, sizeof fw, "%s%s", version[0] == 'v' ? "" : "v", version);
    cJSON *o = cJSON_CreateObject();
    bool ok = o && cJSON_AddBoolToObject(o, key, true) &&
              cJSON_AddStringToObject(o, "msg_type", "heartbeat") &&
              cJSON_AddStringToObject(o, "dev_mac", mac) &&
              cJSON_AddStringToObject(o, "device_name", name) &&
              cJSON_AddStringToObject(o, "version", fw) &&
              cJSON_AddStringToObject(o, "ip", ip) &&
              cJSON_AddNumberToObject(o, "rssi", rssi) &&
              cJSON_AddNumberToObject(o, "uptime_s", uptime) &&
              cJSON_AddStringToObject(o, "time", local) &&
              cJSON_AddBoolToObject(o, "ntp_ok", utc_ms > 0) &&
              cJSON_AddNumberToObject(o, "free_heap", heap) &&
              cJSON_PrintPreallocated(o, out, RESPONSE, false);
    cJSON_Delete(o);
    return ok;
}

const char *parse_ota(const cJSON *o, ota_spec_t *spec) {
    const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "url"));
    cJSON *m = cJSON_GetObjectItemCaseSensitive(o, "md5"), *n = cJSON_GetObjectItemCaseSensitive(o, "size");
    const char *hash = m ? cJSON_GetStringValue(m) : "";
    if (!url || strlen(url) >= sizeof spec->url || strncmp(url, "http://", 7) ||
        !strcspn(url + 7, "/?#") || strpbrk(url, " \t\r\n") || !hash ||
        (n && (!cJSON_IsNumber(n) || n->valuedouble != n->valueint))) {
        return "invalid_ota_url";
    }
    if (*hash && (strlen(hash) != 32 || strspn(hash, "0123456789abcdefABCDEF") != 32)) {
        return "invalid_md5";
    }
    if (n && (n->valueint < 0 || n->valueint > 0x600000)) {
        return "invalid_file_size";
    }
    strcpy(spec->url, url);
    strcpy(spec->md5, hash);
    spec->size = n ? n->valueint : 0;
    return NULL;
}

static bool integer(cJSON *value, int64_t *out) {
    if (!cJSON_IsNumber(value) ||
        !(value->valuedouble >= -9007199254740991.0 && value->valuedouble <= 9007199254740991.0)) {
        return false;
    }
    *out = (int64_t)value->valuedouble;
    return value->valuedouble == *out;
}

// v1 is a flat object. Reject non-integer number syntax before double rounding,
// leading zeroes and control characters accepted by some JSON implementations.
static bool syntax_ok(const char *s) {
    bool string = false;
    for (; *s; s++) {
        if (string && *s == '\\') {
            if (!s[1] || !strncmp(s, "\\u0000", 6)) {
                return false;
            }
            s++;
        } else if (*s == '"') {
            string = !string;
        } else if ((unsigned char)*s < 32 && (string || !strchr(" \r\n\t", *s))) {
            return false;
        } else if (!string && (*s == '-' || isdigit((unsigned char)*s))) {
            if (*s == '-') {
                s++;
            }
            if (!isdigit((unsigned char)*s) || (*s == '0' && isdigit((unsigned char)s[1]))) {
                return false;
            }
            while (isdigit((unsigned char)s[1])) {
                s++;
            }
            if (s[1] && !strchr(",} \t\r\n", s[1])) {
                return false;
            }
        }
    }
    return !string;
}

static const char *parse(request_t *r, const packet_t *p, const char *device) {
    r->command = CMD_UNKNOWN;
    const char *err = "BAD_REQUEST";
    if (p->length <= 0 || p->length > MAX_BODY || memchr(p->data, 0, p->length) ||
        strstr(p->data, "\\u0000")) {
        return err;
    }
    int depth = 0;
    bool quoted = false;
    for (int i = 0; i < p->length; i++) {
        char c = p->data[i];
        if (quoted && c == '\\') {
            i++;
            continue;
        }
        if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '{' || c == '[') && ++depth > 4) {
            return err;
        } else if (!quoted && (c == '}' || c == ']')) {
            depth--;
        }
    }
    cJSON *o = cJSON_ParseWithLengthOpts(p->data, p->length + 1, NULL, true);
    if (!cJSON_IsObject(o)) {
        goto done;
    }
    bool duplicate = false;
    cJSON *it;
    cJSON_ArrayForEach(it, o) {
        if (cJSON_GetObjectItemCaseSensitive(o, it->string) != it) {
            if (!strcmp(it->string, "request_id")) {
                goto done;
            }
            duplicate = true;
        }
        if (it->child) {
            duplicate = true;
        }
    }
#define FIELD(k) cJSON_GetObjectItemCaseSensitive(o, k)
    // MQTT 3.1.1 echoes our own publications on a shared topic. Never answer a reply.
    if (FIELD("status") || FIELD("boot_id") || FIELD("msg_type") || FIELD("error_code")) {
        err = "IGNORE";
        goto done;
    }
    const char *target = cJSON_GetStringValue(FIELD("device_id"));
    if (target && strcmp(target, device)) {
        err = "IGNORE";
        goto done;
    }
    if (FIELD("request_id")) {
        const char *id = cJSON_GetStringValue(FIELD("request_id"));
        if (!id || !*id || strlen(id) > 64 ||
            id[strspn(id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")]) {
            goto done;
        }
        strcpy(r->id, id);
    } else if (!FIELD("x") && !FIELD("y") && !FIELD("type") && !FIELD("mask")) {
        err = "IGNORE";
        goto done;
    }
    const char *type = FIELD("type") ? cJSON_GetStringValue(FIELD("type")) : "measure";
    r->command = type && !strcmp(type, "ota") ? CMD_OTA :
                 type && !strcmp(type, "measure") ? CMD_MEASURE : CMD_UNKNOWN;
    if (duplicate || !syntax_ok(p->data) || (FIELD("device_id") && !target)) {
        goto done;
    }
    int64_t v = 1, x, y, ttl = 800;
    const char *coord = cJSON_GetStringValue(FIELD("coord_space"));
    if ((FIELD("v") || r->command == CMD_OTA) && !integer(FIELD("v"), &v)) {
        goto done;
    }
    if (v != 1) {
        err = "UNSUPPORTED_VERSION";
        goto done;
    }
    if (r->command == CMD_UNKNOWN) {
        err = "UNSUPPORTED_TYPE";
        goto done;
    }
    if (((FIELD("sent_at_ms") || r->command == CMD_OTA) &&
         (!integer(FIELD("sent_at_ms"), &r->sent) || r->sent <= 0)) ||
        (FIELD("ttl_ms") && !integer(FIELD("ttl_ms"), &ttl)) || ttl < 100 || ttl > 2000) {
        goto done;
    }
    r->ttl = ttl;
    if (r->command == CMD_OTA) {
        if (target && r->id[0] && !FIELD("x") && !FIELD("y") && !FIELD("x2") && !FIELD("y2") && !FIELD("mode") &&
            !FIELD("mask") && !FIELD("coord_space") && !FIELD("capture_ts_ms") && !parse_ota(o, &r->ota)) {
            err = NULL;
        }
        goto done;
    }
    if ((FIELD("coord_space") && !coord) || FIELD("url")) {
        goto done;
    }
    if (coord && strcmp(coord, "thermal_px")) {
        err = "UNSUPPORTED_COORD";
        goto done;
    }
    if (FIELD("capture_ts_ms") &&
        (!integer(FIELD("capture_ts_ms"), &r->capture) || r->capture <= 0 ||
         (r->sent && r->capture > r->sent + 100))) {
        goto done;
    }
    const char *mode = cJSON_GetStringValue(FIELD("mode"));
    if (FIELD("mode") && !mode) {
        goto done;
    }
    // A mask request names the exact region (e.g. shoe upper) as 32x24 bits; x/y/x2/y2 are derived from it.
    if (FIELD("mask")) {
        if (FIELD("x") || FIELD("y") || FIELD("x2") || FIELD("y2")) {
            goto done;
        }
        err = parse_mask(r, cJSON_GetStringValue(FIELD("mask")), mode);
        goto done;
    }
    if (!integer(FIELD("x"), &x) || !integer(FIELD("y"), &y)) {
        goto done;
    }
    bool area = FIELD("x2") || FIELD("y2");
    int64_t x2 = x, y2 = y;
    if (area && (!integer(FIELD("x2"), &x2) || !integer(FIELD("y2"), &y2))) {
        goto done;
    }
    err = set_mode(r, area, mode);
    if (err) {
        goto done;
    }
    if (x < 0 || x >= WIDTH || y < 0 || y >= HEIGHT ||
        x2 < 0 || x2 >= WIDTH || y2 < 0 || y2 >= HEIGHT) {
        err = "OUT_OF_RANGE";
        goto done;
    }
    r->x = x;
    r->y = y;
    r->x2 = x2;
    r->y2 = y2;
    err = NULL;
#undef FIELD
done:
    cJSON_Delete(o);
    return err;
}

static int compare_sample(const void *a, const void *b) {
    return *(const int16_t *)a - *(const int16_t *)b;
}

static const char *measure_frame(const frame_t *f, const request_t *r, int64_t now, result_t *out) {
    const profile_t *p = f->profile;
    int left = r->x < r->x2 ? r->x : r->x2, right = r->x > r->x2 ? r->x : r->x2;
    int top = r->y < r->y2 ? r->y : r->y2, bottom = r->y > r->y2 ? r->y : r->y2;
    if (p && r->mode == MEASURE_POINT) {
        int d = p->window / 2;
        left = r->x < d ? 0 : r->x - d;
        top = r->y < d ? 0 : r->y - d;
        right = r->x + d >= WIDTH ? WIDTH - 1 : r->x + d;
        bottom = r->y + d >= HEIGHT ? HEIGHT - 1 : r->y + d;
    }
    *out = (result_t){.seq = f->seq, .mode = r->mode, .x = r->x, .y = r->y, .x2 = r->x2, .y2 = r->y2,
                      .utc = f->utc, .age = now - f->mono, .measured = now};
    if (r->has_mask) {
        out->has_mask = true;
        memcpy(out->mask, r->mask, MASK_BYTES);
    }
    // At most 768 signed Q50 values. Sum in hundredths and round only once.
    int32_t sum = 0;
    int16_t samples[PIXELS];
    int trim = p ? p->trim : 0;
    for (int y = top; y <= bottom; y++) {
        for (int x = left; x <= right; x++) {
            int i = y * WIDTH + x;
            if (r->has_mask && !(r->mask[i / 8] & (1u << (i % 8)))) {
                continue;
            }
            // Count selected pixels before rejecting invalid readings.
            out->total_pixels++;
            if (!(f->valid[i / 8] & (1u << (i % 8)))) {
                continue;
            }
            int t = f->q50[i] * 2;
            if (!out->valid_pixels || t < out->min_centi) {
                out->min_centi = t;
                out->min_index = i;
            }
            if (!out->valid_pixels || t > out->max_centi) {
                out->max_centi = t;
                out->max_index = i;
            }
            sum += t;
            if (trim) {
                samples[out->valid_pixels] = f->q50[i];
            }
            out->valid_pixels++;
        }
    }
    int n = out->valid_pixels;
    if (!n) {
        return r->mode == MEASURE_POINT ? "INVALID_PIXEL" : "NO_VALID_PIXELS";
    }
    int cut = n * trim / 100;
    if (cut) {
        qsort(samples, n, sizeof samples[0], compare_sample);
        for (int i = 0; i < cut; i++) {
            sum -= 2 * (samples[i] + samples[n - i - 1]);
        }
        n -= 2 * cut;
    }
    out->avg_centi = (sum + (sum < 0 ? -n / 2 : n / 2)) / n;
    int *selected = r->mode == MEASURE_MIN ? &out->min_centi :
                    r->mode == MEASURE_MAX ? &out->max_centi : &out->avg_centi;
    out->raw_centi = *selected;
    // Keep all area statistics for the dashboard. Only requested values can fail the query.
    out->avg_valid = !p || correct_temperature(p, out->avg_centi, &out->avg_centi);
    if (r->mode != MEASURE_POINT) {
        out->min_valid = !p || correct_temperature(p, out->min_centi, &out->min_centi);
        out->max_valid = !p || correct_temperature(p, out->max_centi, &out->max_centi);
    }
    out->centi = *selected;
    bool valid = r->mode == MEASURE_MIN ? out->min_valid :
                 r->mode == MEASURE_MAX ? out->max_valid :
                 r->mode == MEASURE_ALL ? out->avg_valid && out->min_valid && out->max_valid : out->avg_valid;
    return valid ? NULL : "INVALID_COMPENSATION";
}

// HTTP accepts plain coordinate integers, a mode or a 32x24 hex mask. Reject ambiguous duplicate keys.
static const char *parse_query(const char *query, request_t *r) {
    char buf[512];
    if (strlen(query) >= sizeof buf) {
        return "BAD_REQUEST";
    }
    strcpy(buf, query);
    const char *keys[] = {"x", "y", "x2", "y2", "mode", "mask"};
    const char *values[6] = {0};
    char *next;
    for (char *key = buf; key; key = next) {
        next = strchr(key, '&');
        if (next) {
            *next++ = 0;
        }
        char *value = strchr(key, '=');
        if (!value || !value[1]) {
            return "BAD_REQUEST";
        }
        *value++ = 0;
        int i = 0;
        while (i < 6 && strcmp(key, keys[i])) {
            i++;
        }
        if (i == 6 || values[i]) {
            return "BAD_REQUEST";
        }
        values[i] = value;
    }
    if (values[5]) {
        if (values[0] || values[1] || values[2] || values[3]) {
            return "BAD_REQUEST";
        }
        return parse_mask(r, values[5], values[4]);
    }
    bool area = values[2] || values[3];
    int xy[4];
    for (int i = 0; i < (area ? 4 : 2); i++) {
        const char *s = values[i];
        if (!s || (!isdigit((unsigned char)*s) && *s != '-')) {
            return "BAD_REQUEST";
        }
        char *end;
        long n = strtol(s, &end, 10);
        if (end == s || *end) {
            return "BAD_REQUEST";
        }
        if (n < 0 || n >= (i % 2 ? HEIGHT : WIDTH)) {
            return "OUT_OF_RANGE";
        }
        xy[i] = n;
    }
    r->x = xy[0];
    r->y = xy[1];
    r->x2 = area ? xy[2] : r->x;
    r->y2 = area ? xy[3] : r->y;
    return set_mode(r, area, values[4]);
}

int http_measure(const char *query, const frame_t *frame, sensor_state_t state, int64_t now,
                 char out[RESPONSE], result_t *last) {
    request_t req = {0};
    result_t result;
    const char *err = parse_query(query, &req);
    int status = 400;
    if (!err) {
        status = 503;
        if (state == FAULT) {
            err = "SENSOR_OFFLINE";
        } else if (state == PAUSED) {
            err = "BUSY";
        } else if (state != READY || !frame->seq) {
            err = "NO_FRAME";
        } else if (now - frame->mono > 250) {
            err = "STALE_FRAME";
        } else {
            status = 422;
            err = measure_frame(frame, &req, now, &result);
        }
    }
    if (err) {
        snprintf(out, RESPONSE, "{\"error\":\"%s\"}", err);
        return status;
    }
    *last = result;
    char temp[16], low[16], high[16];
    format_centi(temp, result.centi);
    if (req.mode == MEASURE_POINT) {
        snprintf(out, RESPONSE, "{\"x\":%d,\"y\":%d,\"temp\":%s}", req.x, req.y, temp);
    } else if (req.mode == MEASURE_ALL) {
        format_centi(low, result.min_centi);
        format_centi(high, result.max_centi);
        snprintf(out, RESPONSE,
                 "{\"avg\":%s,\"min\":%s,\"max\":%s,\"max_x\":%d,\"max_y\":%d,\"min_x\":%d,\"min_y\":%d,"
                 "\"valid_pixels\":%d,\"total_pixels\":%d}",
                 temp, low, high, result.max_index % WIDTH, result.max_index / WIDTH,
                 result.min_index % WIDTH, result.min_index / WIDTH, result.valid_pixels, result.total_pixels);
    } else if (req.mode == MEASURE_AVG) {
        snprintf(out, RESPONSE, "{\"temp\":%s}", temp);
    } else {
        int i = req.mode == MEASURE_MAX ? result.max_index : result.min_index;
        const char *name = measure_mode_name(req.mode);
        snprintf(out, RESPONSE, "{\"temp\":%s,\"%s_x\":%d,\"%s_y\":%d}", temp, name, i % WIDTH, name, i / WIDTH);
    }
    return 200;
}

static const char *select_measurement(const history_t *h, record_t *entry, int64_t now, result_t *out) {
    const request_t *r = &entry->req;
    if (now >= entry->deadline) {
        return "EXPIRED";
    }
    bool timed = r->sent || r->capture;
    if (timed && (!clock_valid(h, now) || entry->generation != h->generation)) {
        return "CLOCK_UNSYNCED";
    }
    if (h->state == FAULT) {
        return "SENSOR_OFFLINE";
    }
    if (h->state == PAUSED) {
        return "BUSY";
    }
    if (h->state != READY || !h->count) {
        return "NO_FRAME";
    }
    const frame_t *best = NULL;
    for (unsigned k = 0; k < h->count; k++) {
        const frame_t *f = &h->frames[(h->head + HISTORY - k) % HISTORY];
        if (timed && f->generation != h->generation) {
            continue;
        }
        if (!best && r->capture && f->utc < r->capture && now < entry->cutoff) {
            return "WAIT";
        }
        if (!best || llabs(f->utc - r->capture) < llabs(best->utc - r->capture)) {
            best = f;
        }
        if (!r->capture) {
            break;
        }
    }
    if (!best) {
        return "NO_FRAME";
    }
    if (r->capture && llabs(best->utc - r->capture) > 150) {
        return "FRAME_OUT_OF_WINDOW";
    }
    if (!r->capture && now - best->mono > 250) {
        return "STALE_FRAME";
    }
    const char *err = measure_frame(best, r, now, out);
    if (!err && (!clock_valid(h, now) || best->generation != h->generation)) {
        out->utc = 0;
    }
    return err;
}

static int compact_reply(record_t *e, const char *err, const result_t *result) {
    if (err) {
        return snprintf(e->reply, RESPONSE, "{\"error\":\"%s\"}", err);
    }
    char temp[16];
    format_centi(temp, result->centi);
    int mx = result->max_index % WIDTH, my = result->max_index / WIDTH;
    int nx = result->min_index % WIDTH, ny = result->min_index / WIDTH;
    if (e->req.mode == MEASURE_MAX) {
        return snprintf(e->reply, RESPONSE, "{\"temp\":%s,\"max_x\":%d,\"max_y\":%d}", temp, mx, my);
    }
    if (e->req.mode == MEASURE_MIN) {
        return snprintf(e->reply, RESPONSE, "{\"temp\":%s,\"min_x\":%d,\"min_y\":%d}", temp, nx, ny);
    }
    if (e->req.mode != MEASURE_ALL) {
        return snprintf(e->reply, RESPONSE, "{\"temp\":%s}", temp);
    }
    char low[16], high[16];
    format_centi(low, result->min_centi);
    format_centi(high, result->max_centi);
    return snprintf(e->reply, RESPONSE,
                    "{\"avg\":%s,\"min\":%s,\"max\":%s,\"max_x\":%d,\"max_y\":%d,\"min_x\":%d,\"min_y\":%d}",
                    temp, low, high, mx, my, nx, ny);
}

static int detailed_reply(service_t *s, record_t *e, const char *err, const result_t *result) {
    const request_t *r = &e->req;
    char prefix[220];
    const char *type = r->command == CMD_OTA ? "ota" : r->command == CMD_MEASURE ? "measure" : "error";
    snprintf(prefix, sizeof prefix,
             "{\"v\":1,\"type\":\"%s\",\"device_id\":\"%s\",\"boot_id\":\"%s\",\"request_id\":\"%s\"",
             type, s->device, s->boot, r->id);
    int len;
    if (err) {
        len = snprintf(e->reply, RESPONSE,
                       "%s,\"status\":\"error\",\"error_code\":\"%s\",\"temperature_c\":null}", prefix, err);
    } else if (r->command == CMD_OTA) {
        len = snprintf(e->reply, RESPONSE, "%s,\"status\":\"accepted\"}", prefix);
    } else {
        char temp[16], delta[24] = "null", area[128] = "", stats[192] = "";
        format_centi(temp, result->centi);
        if (r->mode != MEASURE_POINT) {
            snprintf(area, sizeof area, ",\"x2\":%d,\"y2\":%d,\"valid_pixels\":%d,\"total_pixels\":%d%s",
                     r->x2, r->y2, result->valid_pixels, result->total_pixels,
                     r->has_mask ? ",\"region\":\"mask\"" : "");
        }
        if (r->mode == MEASURE_ALL) {
            char low[16], high[16];
            format_centi(low, result->min_centi);
            format_centi(high, result->max_centi);
            snprintf(stats, sizeof stats,
                     ",\"avg_c\":%s,\"min_c\":%s,\"max_c\":%s,\"min_x\":%d,\"min_y\":%d,\"max_x\":%d,\"max_y\":%d",
                     temp, low, high, result->min_index % WIDTH, result->min_index / WIDTH,
                     result->max_index % WIDTH, result->max_index / WIDTH);
        } else if (r->mode == MEASURE_MAX) {
            snprintf(stats, sizeof stats, ",\"max_x\":%d,\"max_y\":%d",
                     result->max_index % WIDTH, result->max_index / WIDTH);
        } else if (r->mode == MEASURE_MIN) {
            snprintf(stats, sizeof stats, ",\"min_x\":%d,\"min_y\":%d",
                     result->min_index % WIDTH, result->min_index / WIDTH);
        }
        char timestamp[24] = "null";
        if (result->utc) {
            snprintf(timestamp, sizeof timestamp, "%" PRId64, result->utc);
        }
        if (r->capture) {
            snprintf(delta, sizeof delta, "%" PRId64, result->utc - r->capture);
        }
        len = snprintf(e->reply, RESPONSE,
                       "%s,\"status\":\"ok\",\"coord_space\":\"thermal_px\",\"mode\":\"%s\",\"x\":%d,\"y\":%d%s,"
                       "\"temperature_c\":%s%s,\"frame_seq\":%" PRIu32 ",\"frame_ts_ms\":%s"
                       ",\"frame_age_ms\":%" PRId64 ",\"sync_error_ms\":%s,\"sample_mode\":\"%s\"}",
                       prefix, measure_mode_name(r->mode), r->x, r->y, area, temp, stats,
                       result->seq, timestamp, result->age, delta,
                       r->capture ? "nearest_capture" : "latest");
    }
    return len;
}

static bool same_region(const result_t *a, const result_t *b) {
    if (a->has_mask != b->has_mask) {
        return false;
    }
    if (a->has_mask) {
        return !memcmp(a->mask, b->mask, MASK_BYTES);
    }
    return a->x == b->x && a->y == b->y && a->x2 == b->x2 && a->y2 == b->y2;
}

void cache_region(region_cache_t *cache, const result_t *r) {
    if (!r->seq || r->mode == MEASURE_POINT) {
        return;
    }
    int keep = 0, slot = -1, oldest = 0;
    for (int i = 0; i < cache->count; i++) {
        const result_t *entry = &cache->items[i];
        if (!region_visible(entry, r->measured)) {
            continue;
        }
        if (same_region(entry, r)) {
            slot = keep;
        }
        if (keep != i) {
            cache->items[keep] = *entry;
        }
        if (cache->items[keep].measured < cache->items[oldest].measured) {
            oldest = keep;
        }
        keep++;
    }
    if (slot < 0) {
        slot = keep < MAX_REGIONS ? keep++ : oldest;
    }
    cache->items[slot] = *r;
    cache->count = keep;
}

static void answer(service_t *s, record_t *e, const char *err, const result_t *result, emit_fn emit) {
    if (err) {
        s->bad++;
        if (!strcmp(err, "EXPIRED")) {
            s->expired++;
        }
    } else {
        s->ok++;
        if (result) {
            s->last = *result;
            // A single tick can complete several pending measurements.
            if (s->regions) {
                cache_region(s->regions, result);
            }
        }
    }
    int len = e->req.id[0] ? detailed_reply(s, e, err, result) : compact_reply(e, err, result);
    if (len > 0 && len < RESPONSE) {
        emit(e->reply, err ? 0 : e->deadline);
    }
}

static void process(service_t *s, const history_t *h, record_t *e, int64_t now, emit_fn emit) {
    result_t result;
    const char *err = select_measurement(h, e, now, &result);
    if (err && !strcmp(err, "WAIT")) {
        if (e->waiting) {
            return;
        }
        if (s->pending < MAX_PENDING) {
            e->waiting = true;
            s->pending++;
            return;
        }
        answer(s, e, "BUSY", NULL, emit);
        e->req.id[0] = 0;
        return;
    }
    if (e->waiting) {
        e->waiting = false;
        s->pending--;
    }
    e->expires = now + 5000;
    answer(s, e, err, &result, emit);
}

void service_tick(service_t *s, const history_t *h, int64_t now, emit_fn emit) {
    if (s->pending) {
        for (int i = 0; i < 64; i++) {
            if (s->slots[i].waiting) {
                process(s, h, &s->slots[i], now, emit);
            }
        }
    }
}

void service_message(service_t *s, const history_t *h, const packet_t *p, int64_t now, emit_fn emit) {
    record_t tmp = {0}, *slot = NULL;
    request_t *r = &tmp.req;
    const char *err = parse(r, p, s->device);
    if (err && !strcmp(err, "IGNORE")) {
        return;
    }
    if (!r->id[0] && r->command != CMD_MEASURE) {
        s->bad++;
        return;
    }
    if (!err) {
        tmp.generation = h->generation;
        tmp.deadline = (r->sent ? r->sent - h->offset : p->start) + r->ttl;
        tmp.cutoff = p->start + 180;
        if ((r->sent || r->capture) && !clock_valid(h, now)) {
            err = "CLOCK_UNSYNCED";
        } else if ((r->sent || r->capture) && (r->sent ? r->sent : r->capture) > now + h->offset + 100) {
            err = "BAD_REQUEST";
        } else if (now >= tmp.deadline) {
            err = "EXPIRED";
        }
    }
    if (err) {
        answer(s, &tmp, err, NULL, emit);
        return;
    }
    // A latest-frame query without an ID never waits or reuses a previous reply.
    if (!r->id[0] && !r->capture) {
        process(s, h, &tmp, now, emit);
        return;
    }
    for (int i = 0; i < 64; i++) {
        record_t *e = &s->slots[i];
        request_t *prev = &e->req;
        if (!e->waiting && (!prev->id[0] || now >= e->expires)) {
            slot = e;
            continue;
        }
        if (!r->id[0] || strcmp(prev->id, r->id)) {
            continue;
        }
        if (prev->command != r->command ||
            (r->command == CMD_OTA && (prev->ota.size != r->ota.size || strcmp(prev->ota.url, r->ota.url) ||
                                       strcmp(prev->ota.md5, r->ota.md5))) ||
            prev->mode != r->mode || prev->x != r->x || prev->y != r->y || prev->x2 != r->x2 ||
            prev->y2 != r->y2 || prev->sent != r->sent || prev->ttl != r->ttl || prev->capture != r->capture ||
            prev->has_mask != r->has_mask || (r->has_mask && memcmp(prev->mask, r->mask, MASK_BYTES))) {
            answer(s, &tmp, "REQUEST_ID_CONFLICT", NULL, emit);
        } else if (now >= e->deadline) {
            answer(s, &tmp, "EXPIRED", NULL, emit);
        } else {
            s->duplicate++;
            if (!e->waiting) {
                emit(e->reply, e->deadline);
            }
        }
        return;
    }
    if (!slot) {
        answer(s, &tmp, "BUSY", NULL, emit);
        return;
    }
    *slot = tmp;
    if (r->command == CMD_OTA) {
        err = s->start_ota ? s->start_ota(&r->ota, r->id) : "OTA_UNAVAILABLE";
        slot->expires = now + 5000;
        answer(s, slot, err, NULL, emit);
        return;
    }
    process(s, h, slot, now, emit);
}
