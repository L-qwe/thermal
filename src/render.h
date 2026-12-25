#pragma once
#include "thermal.h"
typedef struct {
    const char *device;
    bool wifi, mqtt, synced, pattern;
    int low, high, rotation;
    int64_t now;
    sensor_state_t sensor;
    result_t result;
    region_cache_t regions;
} view_t;
void render(uint16_t *fb, const frame_t *frame, const view_t *v);
