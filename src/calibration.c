#include "thermal.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void profile_defaults(profile_t *p, int number) {
    *p = (profile_t){.emissivity_milli = 950, .background_deci = 250, .gain_10000 = 10000,
                     .window = 5, .trim = 20, .warmup = 180};
    snprintf(p->name, sizeof p->name, "EVA %d", number);
}

// Web values use physical units. Store fixed-point values in NVS.
#define FIELDS(X)                                      \
    X(emissivity, emissivity_milli, 1000, 500, 1000)   \
    X(background, background_deci, 10, -200, 1500)     \
    X(gain, gain_10000, 10000, 5000, 15000)           \
    X(offset, offset_centi, 100, -2000, 2000)         \
    X(window, window, 1, 1, 7)                        \
    X(trim, trim, 1, 0, 40)                           \
    X(warmup, warmup, 1, 0, 600)

void profile_settings(cJSON *o, const profile_t *p, int number) {
    char key[32];
    snprintf(key, sizeof key, "p%d_name", number);
    cJSON_AddStringToObject(o, key, p->name);
#define WRITE(keyname, field, scale, lo, hi)                  \
    snprintf(key, sizeof key, "p%d_" #keyname, number);       \
    cJSON_AddNumberToObject(o, key, (double)p->field / scale);
    FIELDS(WRITE)
#undef WRITE
}

bool profile_update(profile_t profiles[PROFILE_COUNT], const cJSON *value) {
    const char *key = value->string;
    if (key[0] != 'p' || key[1] < '1' || key[1] > '0' + PROFILE_COUNT || key[2] != '_') {
        return false;
    }
    profile_t *p = &profiles[key[1] - '1'];
    key += 3;
    if (!strcmp(key, "name")) {
        if (!cJSON_IsString(value) || !*value->valuestring || strlen(value->valuestring) >= sizeof p->name) {
            return false;
        }
        strcpy(p->name, value->valuestring);
        return true;
    }
    if (!cJSON_IsNumber(value)) {
        return false;
    }
    if (!strcmp(key, "window") && value->valueint % 2 != 1) {
        return false;
    }
#define READ(keyname, field, scale, lo, hi)                                          \
    if (!strcmp(key, #keyname)) {                                                   \
        double n = value->valuedouble * scale, rounded = round(n);                   \
        if (!isfinite(n) || rounded < lo || rounded > hi || fabs(n - rounded) > 1e-7) { \
            return false;                                                           \
        }                                                                           \
        p->field = (int)rounded;                                                     \
        return true;                                                                \
    }
    FIELDS(READ)
#undef READ
    return false;
}

// Approximate grey-body correction on the measured statistic, in kelvin.
// Keep the sensor's apparent temperature and EEPROM unchanged.
bool correct_temperature(const profile_t *p, int raw, int *corrected) {
    int base = raw;
    if (p->emissivity_milli != 1000) {
        double t = raw / 100.0 + 273.15, bg = p->background_deci / 10.0 + 273.15;
        double e = p->emissivity_milli / 1000.0;
        double power = (t * t * t * t - (1 - e) * bg * bg * bg * bg) / e;
        if (t <= 0 || power <= 0) {
            return false;
        }
        base = (int)round((sqrt(sqrt(power)) - 273.15) * 100);
    }
    *corrected = (int)round((double)base * p->gain_10000 / 10000) + p->offset_centi;
    return true;
}
