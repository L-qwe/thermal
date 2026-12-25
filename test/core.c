#include "thermal.h"
#include "render.h"
#include "scanout.h"
#include "cJSON.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static history_t h;
static service_t s = {.device = "thermal-01", .boot = "abcdef0123456789"};
static char response[RESPONSE];
static int messages;
static uint16_t screen[800 * 480];
static void receive(const char *text, int64_t deadline) {
    (void)deadline;
    strcpy(response, text);
    messages++;
    cJSON *o = cJSON_Parse(text);
    assert(o);
    if (strstr(text, "error_code")) {
        assert(cJSON_IsNull(cJSON_GetObjectItem(o, "temperature_c")));
    }
    cJSON_Delete(o);
}
static void input(const char *str, int64_t time, const char *expect) {
    packet_t p = {0};
    assert(fragment(&p, true, false, 0, strlen(str), str, strlen(str), time) == COMPLETE);
    messages = 0;
    service_message(&s, &h, &p, time, receive);
    if (expect && (!messages || !strstr(response, expect))) {
        fprintf(stderr, "wanted %s, received %s\n", expect, response);
    }
    assert(expect ? (messages == 1 && strstr(response, expect)) : messages == 0);
}
#define R(id, xy, extra)                                                                                     \
    "{\"request_id\":\"" id                                                                                  \
    "\",\"coord_space\":\"thermal_px\",\"v\":1,\"sent_at_ms\":1700000001125," xy extra "}"
#define Q(id, extra) R(id, "\"x\":15,\"y\":10", extra)
#define BOX(id, extra) R(id, "\"x\":1,\"y\":1,\"x2\":0,\"y2\":0", extra)

static int starts;
static const char *fake_ota(const ota_spec_t *spec, const char *id) {
    assert(!strcmp(spec->url, "http://fixture.test/app.bin") && spec->size == 1234);
    starts++;
    return !strcmp(id, "busy") ? "BUSY" : NULL;
}

#define OTA(id, extra) "{\"v\":1,\"type\":\"ota\",\"request_id\":\"" id "\",\"sent_at_ms\":1700000001125," \
                       "\"url\":\"http://fixture.test/app.bin\",\"size\":1234" extra "}"
#define TARGET ",\"device_id\":\"thermal-01\""
static void test_commands(void) {
    const char *mac = "AA:BB:CC:11:22:33";
    char pub[TOPIC_SIZE] = "thermal/v1/thermal-01/up", sub[TOPIC_SIZE] = "custom/MAC", out[TOPIC_SIZE];
    migrate_topics("thermal-01", pub, sub, true);
    assert(!strcmp(pub, DEFAULT_TOPIC) && !strcmp(sub, "custom/MAC"));
    migrate_topics("thermal-01", pub, sub, false);
    assert(!strcmp(pub, sub) && expand_topic(out, pub, mac));
    assert(!strcmp(out, "self_device/thermal/AA:BB:CC:11:22:33"));
    assert(expand_topic(out, "x/MAC/{MAC}/MAC", mac));
    assert(!strcmp(out, "x/AABBCC112233/AA:BB:CC:11:22:33/AABBCC112233"));
    assert(!expand_topic(out, "", mac) && !expand_topic(out, " out", mac));
    assert(!expand_topic(out, "plant/#", mac) && !expand_topic(out, "bad/+", mac));
    char long_topic[130];
    memset(long_topic, 'a', 129);
    long_topic[129] = 0;
    assert(!expand_topic(out, long_topic, mac));
    long_topic[128] = 0;
    assert(expand_topic(out, long_topic, mac));
    strcpy(long_topic + 115, "{MAC}");
    assert(!expand_topic(out, long_topic, mac));
    char hb[RESPONSE];
    assert(heartbeat_json(hb, mac, "line \"A\"\n", "1.3.0", "192.168.1.66", -55, 3600, 1700000000000LL, 180000));
    cJSON *obj = cJSON_Parse(hb);
    assert(cJSON_GetArraySize(obj) == 11);
#define VAL(k) cJSON_GetObjectItemCaseSensitive(obj, k)
    assert(cJSON_IsTrue(VAL("AABBCC112233_online")) && cJSON_IsTrue(VAL("ntp_ok")));
    assert(!strcmp(VAL("msg_type")->valuestring, "heartbeat") && !strcmp(VAL("dev_mac")->valuestring, mac));
    assert(!strcmp(VAL("device_name")->valuestring, "line \"A\"\n") && !strcmp(VAL("version")->valuestring, "v1.3.0"));
    assert(!strcmp(VAL("ip")->valuestring, "192.168.1.66") && VAL("rssi")->valueint == -55);
    assert(!strcmp(VAL("time")->valuestring, "2023-11-15 06:13:20"));
    assert(VAL("uptime_s")->valueint == 3600 && VAL("free_heap")->valueint == 180000);
    cJSON_Delete(obj);
#undef VAL
    assert(heartbeat_json(hb, mac, "test", "1.3.0", "", -90, 0, 0, 1234));
    assert(strstr(hb, "1970-01-01 00:00:00") && strstr(hb, "\"ntp_ok\":false"));
    puts("PASS: MAC templates, migration, RS485 11-key heartbeat, UTC+8 and unsynced clock");
    memset(s.slots, 0, sizeof s.slots);
    s.device = "thermal-01";
    s.start_ota = fake_ota;
    input(Q("new", ",\"type\":\"measure\"" TARGET), 1150, "\"type\":\"measure\"");
    uint32_t bad = s.bad;
    input(response, 1150, NULL);
    input(hb, 1150, NULL);
    input("{\"type\":\"status\",\"boot_id\":\"initial\"}", 1150, NULL);
    assert(s.bad == bad);
    input(Q("other", ",\"device_id\":\"other\""), 1150, NULL);
    input(Q("unknown", ",\"type\":\"typo\""), 1150, "UNSUPPORTED_TYPE");
    input(OTA("missing", ""), 1150, "BAD_REQUEST");
    input(OTA("other", ",\"device_id\":\"other\""), 1150, NULL);
    input(OTA("dup", TARGET ",\"type\":\"measure\""), 1150, "BAD_REQUEST");
    input(OTA("bad", TARGET ",\"md5\":\"x\""), 1150, "BAD_REQUEST");
    input(OTA("stale", TARGET), 1925, "EXPIRED");
    input(OTA("new", TARGET), 1150, "REQUEST_ID_CONFLICT");
    assert(!starts);
    h.state = PAUSED;
    input(Q("during", ""), 1150, "BUSY");
    h.state = FAULT;
    input(OTA("upgrade", TARGET), 1150, "\"status\":\"accepted\"");
    assert(strstr(response, "\"type\":\"ota\""));
    input(response, 1150, NULL);
    input(OTA("upgrade", TARGET), 1151, "\"status\":\"accepted\"");
    input(OTA("upgrade", TARGET ",\"md5\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\""), 1151, "REQUEST_ID_CONFLICT");
    assert(starts == 1);
    input(OTA("busy", TARGET), 1152, "BUSY");
    assert(starts == 2);
    puts("PASS: topic validation, command routing, OTA targeting, expiry, replay, conflicts, busy");
}

static void test_areas(void) {
    memset(&h, 0, sizeof h);
    memset(s.slots, 0, sizeof s.slots);
    sync_clock(&h, 1000, 1700000001000LL);
    h.state = READY;
    frame_t f = {.seq = 1, .generation = h.generation, .mono = 1000, .utc = 1700000001000LL};
    memset(f.valid, 255, sizeof f.valid);
    f.q50[0] = -1;
    push_frame(&h, &f);
    input(BOX("box", ""), 1125, "\"mode\":\"all\"");
    assert(strstr(response, "\"avg_c\":-0.01") && strstr(response, "\"min_c\":-0.02"));
    assert(strstr(response, "\"max_x\":1,\"max_y\":0") && s.last.valid_pixels == 4);
    view_t v = {.device = "thermal-01", .result = s.last, .low = 20, .high = 80, .now = 1125};
    render(screen, &f, &v);
    assert(screen[801] == 65535 && screen[38 * 800 + 38] == 65535 && screen[30 * 800 + 30] != 65535);
    v.now += 3000;
    render(screen, &f, &v);
    assert(screen[801] != 65535);
    char original[RESPONSE];
    strcpy(original, response);
    f.seq++;
    f.mono += 125;
    f.utc += 125;
    f.q50[0] = 1;
    push_frame(&h, &f);
    input(BOX("box", ",\"mode\":\"all\""), 1150, "\"frame_seq\":1");
    assert(!strcmp(original, response));
    input(BOX("box", ",\"mode\":\"min\""), 1150, "REQUEST_ID_CONFLICT");
    input(R("box", "\"x\":1,\"y\":1,\"x2\":0,\"y2\":1", ""), 1150, "REQUEST_ID_CONFLICT");
    input(BOX("past", ",\"capture_ts_ms\":1700000001000"), 1150, "\"avg_c\":-0.01");
    input(BOX("avg", ",\"mode\":\"avg\""), 1150, "\"temperature_c\":0.01");
    input(BOX("max", ",\"mode\":\"max\""), 1150, "\"temperature_c\":0.02");
    assert(s.last.avg_centi == 1 && s.last.min_centi == 0 && s.last.max_centi == 2);
    input(BOX("min", ",\"mode\":\"min\""), 1150, "\"temperature_c\":0.00");
    assert(s.last.avg_centi == 1 && s.last.min_centi == 0 && s.last.max_centi == 2);
    input(Q("pt", ",\"mode\":\"point\""), 1150, "\"mode\":\"point\"");
    input(Q("row", ",\"x2\":14,\"y2\":10"), 1150, "\"total_pixels\":2");
    input(Q("one", ",\"x2\":15,\"y2\":10"), 1150, "\"total_pixels\":1");
    input(Q("badmode", ",\"mode\":\"other\""), 1150, "UNSUPPORTED_MODE");
    input(Q("null", ",\"mode\":null"), 1150, "BAD_REQUEST");
    input(Q("missing", ",\"mode\":\"max\""), 1150, "BAD_REQUEST");
    input(Q("half", ",\"x2\":1"), 1150, "BAD_REQUEST");
    input(Q("float", ",\"x2\":1,\"y2\":1.2"), 1150, "BAD_REQUEST");
    input(BOX("extra", ",\"mode\":\"point\""), 1150, "BAD_REQUEST");
    input(BOX("dupe", ",\"x2\":1"), 1150, "BAD_REQUEST");
    input(Q("badx2", ",\"x2\":32,\"y2\":0"), 1150, "OUT_OF_RANGE");
    input(Q("bady2", ",\"x2\":0,\"y2\":-1"), 1150, "OUT_OF_RANGE");
    frame_t *latest = &h.frames[h.head];
    latest->valid[0] &= ~1u;
    input(BOX("partial", ""), 1150, "\"valid_pixels\":3");
    assert(!s.last.centi && !s.last.max_centi && s.last.total_pixels == 4);
    latest->valid[0] = latest->valid[4] = 0;
    input(BOX("empty", ""), 1150, "NO_VALID_PIXELS");
    assert(s.last.valid_pixels == 3);
    memset(latest->valid, 255, sizeof latest->valid);
    for (int i = 0; i < PIXELS; i++) {
        latest->q50[i] = INT16_MIN;
    }
    s.device = "01234567890123456789012345678901";
    latest->seq = UINT32_MAX;
    input(R("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
            "\"x\":31,\"y\":23,\"x2\":0,\"y2\":0", ",\"capture_ts_ms\":1700000001125"),
          1150, "\"temperature_c\":-655.36");
    assert(s.last.valid_pixels == PIXELS && strstr(response, "\"frame_seq\":4294967295"));
    v.result = s.last;
    v.now = 1150;
    render(screen, latest, &v);
    assert(screen[478 * 800 + 638] == 65535 && screen[478 * 800 + 640] == 0x10e4);
    puts("PASS: rectangle bounds, all modes, signed rounding, masking, history, replay, full frame, LCD");
}

static void test_simple(void) {
    memset(&h, 0, sizeof h);
    memset(s.slots, 0, sizeof s.slots);
    s.pending = 0;
    h.state = READY;
    frame_t f = {.mono = 1000};
    memset(f.valid, 255, sizeof f.valid);
    const char *point = "{\"x\":15,\"y\":10}";
    for (int i = 1; i <= 100; ++i) {
        f.seq = i;
        f.q50[10 * WIDTH + 15] = 1000 + i;
        push_frame(&h, &f);
        input(point, 1100, "{\"temp\":");
        assert(s.last.seq == f.seq && s.last.centi == 2000 + 2 * i && !strstr(response, "request_id"));
        input(response, 1100, NULL);
    }
    assert(!strcmp(response, "{\"temp\":22.00}"));
    input("{\"x\":15,\"y\":10,\"x2\":14,\"y2\":9}", 1100,
          "{\"avg\":5.50,\"min\":0.00,\"max\":22.00,\"max_x\":15,\"max_y\":10,\"min_x\":14,\"min_y\":9}");
    input(response, 1100, NULL);
    input("{\"x\":16,\"y\":10,\"x2\":15,\"y2\":9,\"mode\":\"max\"}", 1100,
          "{\"temp\":22.00,\"max_x\":15,\"max_y\":10}");
    input("{\"x\":32,\"y\":10}", 1100, "{\"error\":\"OUT_OF_RANGE\"}");
    input(response, 1100, NULL);
    input("{\"x\":1}", 1100, "BAD_REQUEST");
    input("{\"x\":1,\"y\":1,\"sent_at_ms\":null}", 1100, "BAD_REQUEST");
    input("{\"x\":1,\"y\":1,\"request_id\":null}", 1100, NULL);
    input("{\"x\":1,\"y\":1,\"device_id\":\"other\"}", 1100, NULL);
    input("{\"x\":1,\"y\":1,\"capture_ts_ms\":1700000001125}", 1100, "CLOCK_UNSYNCED");
    input(point, 1251, "STALE_FRAME");
    packet_t p = {0};
    assert(fragment(&p, true, false, 0, strlen(point), point, strlen(point), 300) == COMPLETE);
    service_message(&s, &h, &p, 1100, receive);
    assert(strstr(response, "EXPIRED"));
    const char *with_id = "{\"x\":15,\"y\":10,\"request_id\":\"simple\"}";
    input(with_id, 1100, "\"request_id\":\"simple\"");
    assert(strstr(response, "\"frame_ts_ms\":null"));
    sync_clock(&h, 1100, 1700000001100LL);
    input(point, 1101, "{\"temp\":22.00}");
    assert(s.last.utc == 0);
    f.seq++;
    f.generation = h.generation;
    f.utc = 1700000001125LL;
    f.mono = 1125;
    push_frame(&h, &f);
    input(point, 1130, "{\"temp\":22.00}");
    assert(s.last.utc == f.utc);
    input(with_id, 1130, "\"frame_seq\":100");
    input("{\"x\":1,\"y\":1,\"capture_ts_ms\":1700000001150}", 1150, NULL);
    input("{\"x\":1,\"y\":1,\"capture_ts_ms\":1700000001155}", 1155, NULL);
    assert(s.pending == 2);
    service_tick(&s, &h, 1340, receive);
    assert(messages == 2 && !s.pending && !strcmp(response, "{\"temp\":0.00}"));
    region_cache_t cache = {0};
    s.regions = &cache;
    input("{\"x\":0,\"y\":0,\"x2\":1,\"y2\":1,\"capture_ts_ms\":1700000001350}", 1350, NULL);
    input("{\"x\":2,\"y\":0,\"x2\":3,\"y2\":1,\"capture_ts_ms\":1700000001350}", 1350, NULL);
    assert(s.pending == 2);
    f.seq++;
    f.mono = 1375;
    f.utc = 1700000001375LL;
    push_frame(&h, &f);
    service_tick(&s, &h, 1380, receive);
    assert(messages == 2 && !s.pending && cache.count == 2);
    assert(cache.items[0].x != cache.items[1].x);
    s.regions = NULL;
    input(with_id, 1900, "EXPIRED");
    input("{\"v\":1,\"type\":\"ota\",\"request_id\":\"no-ts\",\"device_id\":\"thermal-01\","
          "\"url\":\"http://fixture.test/app.bin\",\"size\":1234}", 1900, "BAD_REQUEST");
    assert(starts == 2);
    puts("PASS: minimal point/area without NTP or ID, fresh frames, TTL, optional ID and timed queries");
}

static void test_regions(const frame_t *f) {
    view_t v = {.device = "01234567890123456789012345678901", .low = 20, .high = 80, .now = 1010};
    result_t r = {.seq = 1, .mode = MEASURE_ALL, .measured = 1000, .max_valid = true,
                  .has_mask = true, .mask = {1}};
    cache_region(&v.regions, &r);
    r.seq++;
    cache_region(&v.regions, &r);
    assert(v.regions.count == 1 && v.regions.items[0].seq == 2);
    r.mask[0] = 0;
    r.mask[3] = 128;
    r.max_index = 31;
    r.measured = 1010;
    cache_region(&v.regions, &r);
    assert(v.regions.count == 2);
    // Guard the rows before the framebuffer against top-edge number labels.
    static uint16_t guarded[800 * (480 + 2)];
    uint16_t *pixels = guarded + 2 * 800;
    render(pixels, f, &v);
    for (int i = 0; i < 2 * 800; i++) {
        assert(guarded[i] == 0);
    }
    assert(pixels[10 * 800 + 10] == 0xf800 && pixels[10 * 800 + 630] == 0xf800);
    v.now = 1000 + REGION_MS;
    render(pixels, f, &v);
    assert(pixels[10 * 800 + 10] != 0xf800 && pixels[10 * 800 + 630] == 0xf800);
    r.has_mask = false;
    r.measured = v.now;
    r.mode = MEASURE_POINT;
    cache_region(&v.regions, &r);
    assert(v.regions.count == 2);
    r.mode = MEASURE_ALL;
    for (int i = 0; i < MAX_REGIONS; i++) {
        r.x = r.x2 = i;
        cache_region(&v.regions, &r);
    }
    assert(v.regions.count == MAX_REGIONS);
    for (int i = 0; i < MAX_REGIONS; i++) {
        assert(!v.regions.items[i].has_mask);
    }
    puts("PASS: region refresh, expiry, eviction, LCD edges and long device ID");
}

static void test_scanout(const frame_t *f, view_t v) {
    static uint16_t second[LCD_W * LCD_H], block[LCD_W * LCD_BLOCK_LINES];
    scanout_t s = {.frames = {{.pixels = screen}, {.pixels = second}}};
    render(screen, f, &v);
    v.pattern = true;
    render(second, f, &v);
    prepare_scanout(&s.frames[0]);
    prepare_scanout(&s.frames[1]);
    int external = 0;
    for (int y = 0; y < LCD_H; y++) {
        uint8_t flags = s.frames[0].repeat[y];
        if (!(flags & REPEAT_MAP)) {
            external += MAP_W;
        }
        if (!(flags & REPEAT_SIDEBAR)) {
            external += LCD_W - MAP_W;
        }
        if (y % LCD_BLOCK_LINES == 0) {
            assert(!flags);
        }
    }
    assert(external < LCD_W * LCD_H / 2);
    // Publish in the middle of a scan. All rows must still belong to the old frame.
    for (int pass = 0; pass < 3; pass++) {
        const int expected = pass % 2;
        for (int y = 0; y < LCD_H; y += LCD_BLOCK_LINES) {
            if (y == LCD_H / 2) {
                atomic_store(&s.published, 1 - expected);
            }
            memset(block, 0xa5, sizeof block);
            fill_scanout(&s, block, y * LCD_W);
            assert(!memcmp(block, s.frames[expected].pixels + y * LCD_W, sizeof block));
            if (pass && y + LCD_BLOCK_LINES < LCD_H) {
                assert(atomic_load(&s.completed) != expected);
            }
        }
        assert(atomic_load(&s.completed) == expected);
    }
    // Force distinct rows and restart part way through a scan.
    for (int i = 0; i < LCD_W * LCD_H; i++) {
        second[i] = (uint16_t)i;
    }
    prepare_scanout(&s.frames[1]);
    fill_scanout(&s, block, 0);
    fill_scanout(&s, block, 0);
    for (int y = 0; y < LCD_H; y += LCD_BLOCK_LINES) {
        fill_scanout(&s, block, y * LCD_W);
        assert(!memcmp(block, second + y * LCD_W, sizeof block));
    }
    printf("PASS: LCD frame boundaries, restart, exact RGB565 pixels, sample PSRAM reads %d/%d bytes per scan\n",
           external * 2, LCD_W * LCD_H * 2);
}

static void test_landscape(const frame_t *f, view_t v) {
    const int cell = 20;
    for (int check = 0; check < 3; check++) {
        v.rotation = 0;
        v.pattern = check == 2;
        v.result.mode = check == 0 ? MEASURE_POINT : MEASURE_ALL;
        v.result.x = 31;
        v.result.y = 23;
        v.result.x2 = v.result.y2 = 0;
        render(screen, f, &v);
        int x = check ? 1 : WIDTH * cell - cell + cell / 2;
        int y = check ? 1 : HEIGHT * cell - cell + cell / 2;
        if (!v.pattern) {
            assert(screen[y * 800 + x] == 65535);
            assert(screen[641] == 0x10e4);
        }
    }
    puts("PASS: LCD 32x24 landscape, point, rectangle, panel and test pattern");
}

static void test_calibration(void) {
    profile_t profiles[PROFILE_COUNT];
    for (int i = 0; i < PROFILE_COUNT; i++) {
        profile_defaults(&profiles[i], i + 1);
    }
    profile_t *p = &profiles[1];
    assert(p->window == 5 && p->warmup == 180 && p->trim == 20);
    int value;
    assert(correct_temperature(p, 2500, &value) && value == 2500);
    assert(correct_temperature(p, 5000, &value) && value > 5100 && value < 5130);
    cJSON *o = cJSON_Parse("{\"p2_name\":\"white\",\"p2_emissivity\":1,\"p2_background\":25.5,"
                           "\"p2_gain\":1.05,\"p2_offset\":-1.25,\"p2_warmup\":0}");
    cJSON *field;
    cJSON_ArrayForEach(field, o) {
        assert(profile_update(profiles, field));
    }
    cJSON_Delete(o);
    o = cJSON_CreateObject();
    profile_settings(o, p, 2);
    assert(!strcmp(cJSON_GetObjectItem(o, "p2_name")->valuestring, "white"));
    assert(cJSON_GetObjectItem(o, "p2_background")->valuedouble == 25.5 && p->warmup == 0);
    assert(profiles[0].emissivity_milli == 950 && profiles[0].warmup == 180);
    cJSON_Delete(o);
    o = cJSON_Parse("{\"p1_emissivity\":0,\"p1_gain\":1.12345,\"p2_offset\":21,\"p1_window\":4,"
                    "\"p2_trim\":41,\"p3_name\":\"\",\"p4_warmup\":-1,\"p5_offset\":0,\"p4_bad\":0}");
    cJSON_ArrayForEach(field, o) {
        assert(!profile_update(profiles, field));
    }
    cJSON_Delete(o);
    frame_t frame = {.seq = 8, .mono = 100, .profile = p};
    memset(frame.valid, 255, sizeof frame.valid);
    for (int i = 0; i < PIXELS; i++) {
        frame.q50[i] = 2500;
    }
    frame.q50[0] = 1500;
    frame.q50[1] = 5000;
    result_t last = {0};
    char body[RESPONSE];
    assert(http_measure("x=0&y=0", &frame, WARMING, 200, body, &last) == 503);
    assert(http_measure("x=0&y=0", &frame, READY, 200, body, &last) == 200);
    assert(last.total_pixels == 9 && last.raw_centi == 5000 && last.centi == 5125);
    assert(http_measure("x=0&y=0&x2=4&y2=4", &frame, READY, 200, body, &last) == 200);
    assert(!strcmp(body, "{\"avg\":51.25,\"min\":30.25,\"max\":103.75,\"max_x\":1,\"max_y\":0,"
                         "\"min_x\":0,\"min_y\":0,\"valid_pixels\":25,\"total_pixels\":25}"));
    assert(http_measure("x=0&y=0&x2=31&y2=23&mode=max", &frame, READY, 200, body, &last) == 200);
    assert(last.centi == 10375 && last.max_index == 1);
    assert(last.avg_valid && last.min_valid && last.max_valid && last.raw_centi == 10000);
    assert(last.avg_centi == 5125 && last.min_centi == 3025 && last.max_centi == 10375);
    h = (history_t){.state = READY};
    push_frame(&h, &frame);
    input("{\"x\":0,\"y\":0,\"x2\":4,\"y2\":4,\"mode\":\"min\"}", 200, "\"temp\":30.25");
    assert(s.last.raw_centi == 3000 && s.last.avg_valid && s.last.min_valid && s.last.max_valid);
    assert(s.last.avg_centi == 5125 && s.last.min_centi == 3025 && s.last.max_centi == 10375);
    input("{\"x\":0,\"y\":0}", 200, "\"temp\":51.25");
    assert(s.last.raw_centi == 5000 && s.last.total_pixels == 9);
    p->emissivity_milli = 500;
    p->background_deci = 1500;
    assert(http_measure("x=0&y=0", &frame, READY, 200, body, &last) == 422);
    assert(strstr(body, "INVALID_COMPENSATION") && last.centi == 10375);
    // A failed correction of an extra dashboard statistic must not break a valid max query.
    frame.q50[1] = 10000;
    assert(http_measure("x=0&y=0&x2=4&y2=4&mode=max", &frame, READY, 200, body, &last) == 200);
    assert(last.max_valid && !last.min_valid && !last.avg_valid && last.centi == last.max_centi);
    assert(http_measure("x=0&y=0&x2=4&y2=4", &frame, READY, 200, body, &last) == 422);
    assert(last.mode == MEASURE_MAX);
    h = (history_t){0};
    puts("PASS: profiles, calibration, trimmed windows, edges, HTTP/MQTT consistency and invalid compensation");
}

static void test_http_measure(void) {
    frame_t frame = {.seq = 1, .mono = 100};
    result_t last = {0};
    memset(frame.valid, 255, sizeof frame.valid);
    for (int i = 0; i < PIXELS; i++) {
        frame.q50[i] = 1000 + i;
    }
    char body[RESPONSE];
#define HTTP(q, code, expected) do { \
    assert(http_measure(q, &frame, READY, 350, body, &last) == code); \
    assert(!strcmp(body, expected)); \
} while (0)
    HTTP("x=15&y=10", 200, "{\"x\":15,\"y\":10,\"temp\":26.70}");
    assert(last.seq == 1 && last.measured == 350 && last.mode == MEASURE_POINT);
    assert(last.x == 15 && last.y == 10 && last.centi == 2670);
    HTTP("x=10&y=6&x2=20&y2=14", 200,
         "{\"avg\":26.70,\"min\":24.04,\"max\":29.36,\"max_x\":20,\"max_y\":14,"
         "\"min_x\":10,\"min_y\":6,\"valid_pixels\":99,\"total_pixels\":99}");
    assert(last.mode == MEASURE_ALL && last.x == 10 && last.y == 6 && last.x2 == 20 && last.y2 == 14);
    assert(last.valid_pixels == 99 && last.total_pixels == 99);
    assert(last.centi == 2670 && last.min_centi == 2404 && last.max_centi == 2936);
    HTTP("x=0&y=0&x2=31&y2=23&mode=max", 200, "{\"temp\":35.34,\"max_x\":31,\"max_y\":23}");
    HTTP("mode=min&x2=0&y2=0&x=31&y=23", 200, "{\"temp\":20.00,\"min_x\":0,\"min_y\":0}");
    HTTP("x=1&y=1&x2=0&y2=0&mode=avg", 200, "{\"temp\":20.33}");
    assert(last.avg_centi == 2033 && last.min_centi == 2000 && last.max_centi == 2066);
    HTTP("x=32&y=0", 400, "{\"error\":\"OUT_OF_RANGE\"}");
    HTTP("y=-1&x=0", 400, "{\"error\":\"OUT_OF_RANGE\"}");
    HTTP("x=15&y=10&mode=foo", 400, "{\"error\":\"UNSUPPORTED_MODE\"}");
    const char *bad[] = {"", "y=1", "x=2&y=3&x2=0", "x=1&x=2&y=1", "x=2&y=3&mode=max", "x=&y=0",
                         "x=1.0&y=2", "x=+1&y=0", "x=-&y=2", "x=1&y=2&", "x=1&y=2&z=3"};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        HTTP(bad[i], 400, "{\"error\":\"BAD_REQUEST\"}");
    }
    assert(last.mode == MEASURE_AVG && last.centi == 2033);
    frame.q50[0] = -1;
    HTTP("x=0&y=0&mode=point", 200, "{\"x\":0,\"y\":0,\"temp\":-0.02}");
    frame.valid[0] = 0;
    HTTP("x=0&y=0", 422, "{\"error\":\"INVALID_PIXEL\"}");
    HTTP("x=0&y=0&x2=7&y2=0", 422, "{\"error\":\"NO_VALID_PIXELS\"}");
    assert(last.mode == MEASURE_POINT && last.centi == -2);
    HTTP("x=0&y=0&x2=8&y2=0&mode=all", 200,
         "{\"avg\":20.16,\"min\":20.16,\"max\":20.16,\"max_x\":8,\"max_y\":0,"
         "\"min_x\":8,\"min_y\":0,\"valid_pixels\":1,\"total_pixels\":9}");
    // Mask region: exact pixels (0,0) and (1,0) without the rest of the rectangle.
    frame.valid[0] = 255;
    frame.q50[0] = 1000;
    uint8_t m[MASK_BYTES] = {0};
    m[0] = 0x03;
    char hex[MASK_HEX + 1], q[512];
    encode_mask(m, hex);
    snprintf(q, sizeof q, "mask=%s&mode=all", hex);
    HTTP(q, 200,
         "{\"avg\":20.01,\"min\":20.00,\"max\":20.02,\"max_x\":1,\"max_y\":0,"
         "\"min_x\":0,\"min_y\":0,\"valid_pixels\":2,\"total_pixels\":2}");
    assert(last.has_mask && last.total_pixels == 2 && last.x == 0 && last.y == 0 && last.x2 == 1 && last.y2 == 0);
    assert(memcmp(last.mask, m, MASK_BYTES) == 0);
    snprintf(q, sizeof q, "mask=%s&mode=max", hex);
    HTTP(q, 200, "{\"temp\":20.02,\"max_x\":1,\"max_y\":0}");
    HTTP("mask=00", 400, "{\"error\":\"BAD_REQUEST\"}");
    snprintf(q, sizeof q, "mask=%s&x=0&y=0", hex);
    HTTP(q, 400, "{\"error\":\"BAD_REQUEST\"}");
    assert(http_measure("mask=03zz", &frame, READY, 350, body, &last) == 400);
    assert(!strcmp(body, "{\"error\":\"BAD_REQUEST\"}"));
    assert(http_measure("x=0&y=0", &frame, FAULT, 250, body, &last) == 503 && strstr(body, "SENSOR_OFFLINE"));
    assert(http_measure("x=0&y=0", &frame, PAUSED, 250, body, &last) == 503 && strstr(body, "BUSY"));
    assert(http_measure("x=0&y=0", &frame, READY, 351, body, &last) == 503 && strstr(body, "STALE_FRAME"));
    frame.seq = 0;
    assert(http_measure("x=0&y=0", &frame, READY, 351, body, &last) == 503 && strstr(body, "NO_FRAME"));
    assert(last.seq == 1 && last.mode == MEASURE_MAX && last.valid_pixels == 2 && last.total_pixels == 2 &&
           last.has_mask && last.centi == 2002);
#undef HTTP
    puts("PASS: HTTP point, region, extrema, invalid requests, unavailable frames");
}

static void test_mask_region(void) {
    memset(&h, 0, sizeof h);
    memset(s.slots, 0, sizeof s.slots);
    s.pending = 0;
    sync_clock(&h, 1000, 1700000001000LL);
    h.state = READY;
    frame_t f = {.seq = 7, .mono = 1000};
    memset(f.valid, 255, sizeof f.valid);
    for (int i = 0; i < PIXELS; i++) {
        f.q50[i] = 1000 + i;
    }
    push_frame(&h, &f);
    uint8_t m[MASK_BYTES] = {0};
    m[0] = 0x03;
    char hex[MASK_HEX + 1], msg[512];
    encode_mask(m, hex);
    snprintf(msg, sizeof msg, "{\"mask\":\"%s\",\"mode\":\"all\"}", hex);
    input(msg, 1100,
          "{\"avg\":20.01,\"min\":20.00,\"max\":20.02,\"max_x\":1,\"max_y\":0,\"min_x\":0,\"min_y\":0}");
    assert(s.last.has_mask && s.last.valid_pixels == 2 && s.last.total_pixels == 2);
    assert(s.last.x == 0 && s.last.y == 0 && s.last.x2 == 1 && s.last.y2 == 0);
    snprintf(msg, sizeof msg, "{\"mask\":\"%s\",\"mode\":\"max\"}", hex);
    input(msg, 1100, "{\"temp\":20.02,\"max_x\":1,\"max_y\":0}");
    input("{\"mask\":\"00\"}", 1100, "BAD_REQUEST");
    input("{\"mask\":\"03\",\"x\":1,\"y\":1}", 1100, "BAD_REQUEST");
    snprintf(msg, sizeof msg, "{\"request_id\":\"mask1\",\"mask\":\"%s\",\"mode\":\"all\"}", hex);
    input(msg, 1100, "\"region\":\"mask\"");
    assert(strstr(response, "\"max_x\":1,\"max_y\":0") && strstr(response, "\"avg_c\":20.01"));
    input(msg, 1100, "\"region\":\"mask\"");
    m[0] = 0x01;
    encode_mask(m, hex);
    snprintf(msg, sizeof msg, "{\"request_id\":\"mask1\",\"mask\":\"%s\",\"mode\":\"all\"}", hex);
    input(msg, 1100, "REQUEST_ID_CONFLICT");
    puts("PASS: mask region MQTT queries, coordinates, validation and replay conflict");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_http_measure();
    char t[16];
    uint16_t raw[768] = {0};
    raw[767] = 0x03b7; raw[735] = 0xfa22; raw[703] = 0xffff; raw[671] = 0;
    const char *temps[] = {"19.02", "-17.38", "-15.52", "-0.02"};
    frame_t f = {.seq = 1, .generation = 1, .mono = 1000, .utc = 1700000001000LL};
    convert_frame(&f, raw, false, false);
    for (int i = 0; i < 4; i++) {
        format_centi(t, f.q50[i] * 2);
        assert(!strcmp(t, temps[i]));
    }
    for (int i = 0; i < 768; i++) {
        raw[i] = 1000 + i;
    }
    uint16_t defects[4] = {31, 0x8184, 65535, 0};
    sensor_to_thermal(&f, raw, defects, false, false);
    assert(f.q50[0] == 1767 && !(f.valid[31 / 8] & (1u << 7)) && !(f.valid[655 / 8] & (1u << (655 % 8))));
    sensor_to_thermal(&f, raw, defects, true, true);
    assert(f.q50[767] == 1767 && !(f.valid[(767 - 31) / 8] & (1u << ((767 - 31) % 8))));
    convert_frame(&f, raw, true, true);
    assert(f.q50[0] == 1000 && f.q50[767] == 1767);
    convert_frame(&f, raw, false, false);
    assert(f.q50[0] == 1767 && f.q50[767] == 1000);
    push_frame(&h, &f);
    input(Q("clock", ""), 1125, "CLOCK_UNSYNCED");
    sync_clock(&h, 1000, 1700000001000LL);
    input(Q("warm", ""), 1125, "NO_FRAME");
    h.state = READY;
    input(R("a", "\"x\":0,\"y\":0", ""), 1125, "\"temperature_c\":35.34");
    input(R("b", "\"x\":31,\"y\":0", ""), 1125, "20.62");
    input(R("c", "\"x\":0,\"y\":23", ""), 1125, "34.72");
    input(R("d", "\"x\":31,\"y\":23", ""), 1125, "20.00");
    view_t v = {
        .device = "thermal-01", .result = s.last, .low = 20, .high = 80, .sensor = READY, .now = 1125};
    test_regions(&f);
    test_scanout(&f, v);
    test_landscape(&f, v);
    render(screen, &f, &v);
    assert(screen[470 * 800 + 630] == 65535 && screen[470 * 800 + 628] == 0);
    for (int i = 0; i < 4; i++) {
        v.result.x = i % 2 ? 31 : 0;
        v.result.y = i > 1 ? 23 : 0;
        render(screen, &f, &v);
        assert(screen[(20 * v.result.y + 10) * 800 + 20 * v.result.x + 10] == 65535);
    }
    v.pattern = true;
    render(screen, &f, &v);
    assert(screen[80 * 800] == 0xf800 && screen[80 * 800 + 160] == 0x7e0 && screen[80 * 800 + 320] == 31);
    for (int i = 0; i < 16; i++) {
        assert(screen[200 * 800 + i * 50] == (1 << i));
    }
    input(R("oor", "\"x\":32,\"y\":0", ""), 1125, "OUT_OF_RANGE");
    input(R("neg", "\"x\":-1,\"y\":0", ""), 1125, "OUT_OF_RANGE");
    input(R("bottom", "\"x\":0,\"y\":24", ""), 1125, "OUT_OF_RANGE");
    input(R("float", "\"x\":0.5,\"y\":0", ""), 1125, "BAD_REQUEST");
    input(R("string", "\"x\":\"1\",\"y\":0", ""), 1125, "BAD_REQUEST");
    input(R("missing", "\"x\":0", ""), 1125, "BAD_REQUEST");
    input(Q("repeat", ",\"x\":0"), 1125, "BAD_REQUEST");
    input(Q("repeat", ",\"request_id\":\"abc\""), 1125, NULL);
    input(Q("evil", ",\"ttl_ms\":9007199254740992"), 1125, "BAD_REQUEST");
    input(Q("nul", ",\"tag\":\"\\u0000\""), 1125, NULL);
    input(Q("bad", "") "oops", 1125, NULL);
    f.seq++;
    f.q50[10 * WIDTH + 15] = 1335;
    push_frame(&h, &f);
    packet_t p = {0};
    const char *payload = Q("split", "");
    int length = strlen(payload);
    assert(fragment(&p, true, true, 0, length, payload, length, 1125) == DROPPED);
    assert(fragment(&p, false, false, 0, length, payload, length, 1125) == DROPPED);
    assert(fragment(&p, true, false, 0, 513, payload, 10, 1125) == DROPPED);
    assert(fragment(&p, true, false, 0, length, payload, 10, 1125) == MORE);
    assert(fragment(&p, false, false, 12, length, payload + 12, length - 12, 1125) == DROPPED);
    assert(fragment(&p, true, false, 0, length, payload, 10, 1125) == MORE);
    assert(fragment(&p, false, false, 10, length, payload + 10, length - 10, 1126) == COMPLETE);
    service_message(&s, &h, &p, 1126, receive);
    assert(strstr(response, "26.70"));
    char before[RESPONSE];
    strcpy(before, response);
    f.seq = 2;
    f.utc += 125;
    f.mono += 125;
    push_frame(&h, &f);
    input(payload, 1200, "26.70");
    assert(!strcmp(before, response) && s.duplicate == 1);
    input(R("split", "\"x\":1,\"y\":10", ""), 1200, "REQUEST_ID_CONFLICT");
    input(Q("exp", ""), 1925, "EXPIRED");
    input(Q("future", ""), 1024, "BAD_REQUEST");
    input(Q("old", ""), 1376, "STALE_FRAME");
    input(Q("nearest", ",\"capture_ts_ms\":1700000001060"), 1200, "\"sync_error_ms\":-60");
    input(Q("tooearly", ",\"capture_ts_ms\":1700000000600"), 1200, "FRAME_OUT_OF_WINDOW");
    input(Q("wait", ",\"capture_ts_ms\":1700000001185"), 1200, NULL);
    input(Q("wait", ",\"capture_ts_ms\":1700000001185"), 1201, NULL);
    assert(s.pending == 1);
    f.seq++;
    f.mono += 120;
    f.utc += 120;
    push_frame(&h, &f);
    service_tick(&s, &h, 1280, receive);
    assert(!s.pending && messages == 1 && strstr(response, "\"sync_error_ms\":60"));
    h.frames[h.head].valid[335 / 8] = 0;
    input(Q("invalid", ""), 1280, "INVALID_PIXEL");
    h.state = FAULT;
    input(Q("offline", ""), 1280, "SENSOR_OFFLINE");
    h.state = READY;
    sync_clock(&h, 1280, 1700000002000LL);
    input(Q("jump", ",\"ttl_ms\":2000"), 1280, "NO_FRAME");
    sync_clock(&h, 1280, 1700000001280LL);
    h.count = 0;
    f.mono = 1000;
    f.utc = 1700000001000LL;
    f.generation = h.generation;
    push_frame(&h, &f);
    input(Q("timeout", ",\"capture_ts_ms\":1700000001200"), 1300, NULL);
    service_tick(&s, &h, 1480, receive);
    assert(strstr(response, "FRAME_OUT_OF_WINDOW"));
    input(Q("expire_wait", ",\"capture_ts_ms\":1700000001200,\"ttl_ms\":400"), 1490, NULL);
    service_tick(&s, &h, 1525, receive);
    assert(strstr(response, "EXPIRED"));
    for (int i = 0; i < 32; i++) {
        f.seq++;
        push_frame(&h, &f);
    }
    assert(h.count == 16);
    memset(s.slots, 0, sizeof s.slots);
    f.mono = 1100;
    f.utc = 1700000001100LL;
    push_frame(&h, &f);
    for (int i = 0; i < 9; i++) {
        char msg[256];
        snprintf(msg, sizeof msg, Q("wait%d", ",\"capture_ts_ms\":1700000001200"), i);
        input(msg, 1200, i == 8 ? "BUSY" : NULL);
    }
    assert(s.pending == 8);
    h.state = FAULT;
    messages = 0;
    service_tick(&s, &h, 1201, receive);
    assert(messages == 8 && !s.pending && strstr(response, "SENSOR_OFFLINE"));
    h.state = READY;
    for (int i = 0; i < 57; i++) {
        char msg[256];
        snprintf(msg, sizeof msg, Q("fill%d", ""), i);
        input(msg, 1205, i == 56 ? "BUSY" : "26.70");
    }
    input(Q("fill1", ""), 1220, "26.70");
    assert(!clock_valid(&h, h.synced_at + 7200000));
    assert(valid_device("thermal-01") && !valid_device("illegal/topic"));
    test_areas();
    test_mask_region();
    test_commands();
    test_simple();
    test_calibration();
    puts("PASS: conversion, mirroring, corners, RGB565, validation, fragments, replay, clock generations, "
         "matching, waiting, faults");
}
