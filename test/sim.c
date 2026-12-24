// Host-only adapter for a loopback broker. Never linked into the target.
#include "thermal.h"
#include <stdio.h>
#include <inttypes.h>
#include <string.h>

static history_t h;
static bool replied;
static const char *mock_ota(const ota_spec_t *spec, const char *id) {
    // The loopback simulator only acknowledges the command. Never download an image.
    return *id && !strcmp(spec->url, "http://fixture.test/app.bin") ? NULL : "OTA_UNAVAILABLE";
}
static service_t s = {.device = "thermal-01", .boot = "0123456789abcdef", .start_ota = mock_ota};
static void output(const char *body, int64_t deadline) {
    (void)deadline;
    replied = true;
    puts(body);
    fflush(stdout);
}
int main(void) {
    packet_t p = {0};
    frame_t f = {0};
    uint16_t raw[768];
    for (int i = 0; i < 768; i++) {
        raw[i] = 1000 + i;
    }
    convert_frame(&f, raw, false, false);
    h.state = READY;
    char line[600];
    while (fgets(line, sizeof line, stdin)) {
        int64_t utc;
        if (sscanf(line, "%" SCNd64, &utc) != 1) {
            break;
        }
        char *payload = strchr(line, ' ') + 1;
        p.length = strcspn(payload, "\r\n");
        if (p.length > MAX_BODY) {
            break;
        }
        memcpy(p.data, payload, p.length);
        p.data[p.length] = 0;
        if (!h.generation) {
            sync_clock(&h, 1000, utc);
        }
        p.start = utc - h.offset;
        f.generation = h.generation;
        f.utc = utc;
        f.mono = p.start;
        f.seq++;
        push_frame(&h, &f);
        replied = false;
        service_message(&s, &h, &p, p.start, output);
        service_tick(&s, &h, p.start + 180, output);
        if (!replied) {
            puts("");
            fflush(stdout);
        }
    }
    return 0;
}
