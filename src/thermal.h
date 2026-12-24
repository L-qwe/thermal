#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "cJSON.h"

enum { WIDTH = 32, HEIGHT = 24, PIXELS = 768, HISTORY = 16, MAX_BODY = 512, RESPONSE = 640, MAX_PENDING = 8 };
enum { TOPIC_SIZE = 129 };
#define DEFAULT_TOPIC "self_device/thermal/{MAC}"
typedef enum { WARMING, READY, FAULT, PAUSED } sensor_state_t;
enum { PROFILE_COUNT = 4 };
typedef struct {
    char name[49];
    int emissivity_milli, background_deci, gain_10000, offset_centi;
    int window, trim, warmup;
} profile_t;
void profile_defaults(profile_t *p, int number);
void profile_settings(cJSON *o, const profile_t *p, int number);
bool profile_update(profile_t profiles[PROFILE_COUNT], const cJSON *value);
bool correct_temperature(const profile_t *p, int raw, int *corrected);
typedef struct {
    uint32_t seq, generation;
    int64_t mono, utc;
    int16_t q50[PIXELS];
    uint8_t valid[96];
    const profile_t *profile; // Immutable for this boot. Not part of the binary pixel payload.
} frame_t;
typedef struct {
    frame_t frames[HISTORY];
    unsigned head, count;
    sensor_state_t state;
    uint32_t generation;
    int64_t offset, synced_at;
} history_t;
typedef enum { MEASURE_POINT, MEASURE_AVG, MEASURE_MIN, MEASURE_MAX, MEASURE_ALL } measure_mode_t;
typedef enum { CMD_MEASURE, CMD_OTA, CMD_UNKNOWN } command_t;
typedef struct {
    char url[513], md5[33];
    int size;
} ota_spec_t;
typedef struct {
    char id[65];
    command_t command;
    ota_spec_t ota;
    measure_mode_t mode;
    int x, y, x2, y2, ttl;
    int64_t sent, capture;
} request_t;
typedef struct {
    uint32_t seq;
    measure_mode_t mode;
    int x, y, x2, y2;
    int centi, raw_centi, avg_centi, min_centi, max_centi, min_index, max_index;
    bool avg_valid, min_valid, max_valid;
    int valid_pixels, total_pixels;
    int64_t utc, age, measured;
} result_t;
typedef struct {
    int length, total;
    int64_t start;
    char data[MAX_BODY + 1];
} packet_t;
typedef enum { DROPPED, MORE, COMPLETE } fragment_t;
typedef struct {
    request_t req;
    int64_t deadline, cutoff, expires;
    uint32_t generation;
    bool waiting;
    char reply[RESPONSE];
} record_t;
typedef struct {
    record_t slots[64];
    int pending;
    uint32_t ok, bad, duplicate, expired;
    result_t last;
    const char *device, *boot;
    const char *(*start_ota)(const ota_spec_t *spec, const char *request_id);
} service_t;
typedef void (*emit_fn)(const char *json, int64_t deadline);
void convert_frame(frame_t *f, const uint16_t *raw, bool flip_x, bool flip_y);
void sensor_to_thermal(frame_t *f, const uint16_t *raw, const uint16_t defects[4], bool flip_x, bool flip_y);
void push_frame(history_t *h, const frame_t *f);
fragment_t fragment(packet_t *p, bool correct_topic, bool retained, int offset, int total, const char *data,
                    int len, int64_t now);
void service_tick(service_t *s, const history_t *h, int64_t now, emit_fn emit);
void service_message(service_t *s, const history_t *h, const packet_t *p, int64_t now, emit_fn emit);
const char *measure_mode_name(measure_mode_t mode);
int http_measure(const char *query, const frame_t *frame, sensor_state_t state, int64_t now,
                 char out[RESPONSE], result_t *last);
void format_centi(char dest[16], int centi);
bool valid_device(const char *id);
void migrate_topics(const char *device, char pub[TOPIC_SIZE], char sub[TOPIC_SIZE], bool from_v3);
bool expand_topic(char out[TOPIC_SIZE], const char *pattern, const char *mac);
bool heartbeat_json(char out[RESPONSE], const char *mac, const char *name, const char *version,
                    const char *ip, int rssi, uint32_t uptime, int64_t utc_ms, uint32_t heap);
const char *parse_ota(const cJSON *o, ota_spec_t *spec);
bool clock_valid(const history_t *h, int64_t now);
void sync_clock(history_t *h, int64_t mono, int64_t utc);
