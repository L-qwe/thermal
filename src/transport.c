#include "app.h"
#include "mqtt_client.h"
#include "esp_heap_caps.h"
#include "esp_wifi.h"

typedef struct {
    char body[RESPONSE];
    int64_t deadline;
} outbound_t;
static QueueHandle_t requests, replies;
static esp_mqtt_client_handle_t client;
static char pub_topic[TOPIC_SIZE], sub_topic[TOPIC_SIZE];
static packet_t incoming;
static int subscription = -1;
static atomic_bool announce;
static atomic_bool retry_subscription;

static void event(void *arg, esp_event_base_t base, int32_t type, void *data) {
    esp_mqtt_event_handle_t e = data;
    switch (type) {
    case MQTT_EVENT_CONNECTED:
        reconnects++;
        subscription = esp_mqtt_client_subscribe_single(e->client, sub_topic, 1);
        retry_subscription = subscription < 0;
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if (e->msg_id == subscription && e->data_len == 1 && e->data && (uint8_t)e->data[0] == 1) {
            lock();
            status.mqtt = true;
            unlock();
            announce = true;
        } else {
            ESP_LOGE("mqtt", "subscription denied or QoS below 1");
            retry_subscription = true;
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        subscription = -1;
        retry_subscription = false;
        incoming.total = 0;
        lock();
        status.mqtt = false;
        unlock();
        break;
    case MQTT_EVENT_DATA: {
        bool matches =
            e->topic && e->topic_len == strlen(sub_topic) && !memcmp(e->topic, sub_topic, e->topic_len);
        fragment_t state = fragment(&incoming, matches, e->retain, e->current_data_offset, e->total_data_len,
                                    e->data, e->data_len, ms());
        if (state == DROPPED || (state == COMPLETE && xQueueSend(requests, &incoming, 0) != pdTRUE)) {
            rx_drop++;
        }
        break;
    }
    default:
        break;
    }
}

static void queue_result(const char *body, int64_t deadline) {
    outbound_t msg = {.deadline = deadline};
    strlcpy(msg.body, body, sizeof msg.body);
    if (xQueueSend(replies, &msg, 0) != pdTRUE) {
        pub_drop++;
    }
}

static const char *schedule_ota(const ota_spec_t *spec, const char *id) {
    // service_message already owns the status mutex. Never wait for another maintenance operation.
    if (!xSemaphoreTake(maintenance, 0)) {
        return "BUSY";
    }
    if (start_ota_locked(spec, id)) {
        xSemaphoreGive(maintenance);
        return "OTA_UNAVAILABLE";
    }
    return NULL;
}

static void commands(void *arg) {
    service_t *s = arg;
    packet_t p;
    for (;;) {
        bool data = xQueueReceive(requests, &p, pdMS_TO_TICKS(s->pending ? 5 : 200)) == pdTRUE;
        if (!data && !s->pending) {
            continue;
        }
        lock();
        int64_t now = ms();
        service_tick(s, history, now, queue_result);
        if (data) {
            service_message(s, history, &p, now, queue_result);
        }
        status.result = s->last;
        status.ok = s->ok;
        status.bad = s->bad;
        status.expired = s->expired;
        status.duplicate = s->duplicate;
        unlock();
    }
}

static bool begin_client(void) {
    char id[40], will[160], key[TOPIC_SIZE];
    snprintf(id, sizeof id, "th-%s", cfg.device);
    expand_topic(key, "MAC_online", mac);
    snprintf(will, sizeof will, "{\"%.19s\":false,\"msg_type\":\"heartbeat\",\"dev_mac\":\"%s\"}", key, mac);
    esp_mqtt_client_config_t options = {
        .broker.address = {.hostname = cfg.host,
                           .port = cfg.port,
                           .transport = MQTT_TRANSPORT_OVER_TCP},
        .credentials = {.client_id = id,
                        .username = *cfg.user ? cfg.user : NULL,
                        .authentication.password = *cfg.password ? cfg.password : NULL},
        .session = {.keepalive = 30,
                    .protocol_ver = MQTT_PROTOCOL_V_3_1_1,
                    .last_will = {.topic = pub_topic, .msg = will, .qos = 1, .retain = true}},
        .network = {.reconnect_timeout_ms = 5000, .timeout_ms = 5000},
        .outbox.limit = 8192,
        .buffer.size = 1024,
        .task.stack_size = 7168};
    client = esp_mqtt_client_init(&options);
    if (!client) {
        return false;
    }
    if (esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, event, NULL) != ESP_OK ||
        esp_mqtt_client_start(client) != ESP_OK) {
        esp_mqtt_client_destroy(client);
        client = NULL;
        return false;
    }
    return true;
}

static bool publish(const char *json, bool retain) {
    if (esp_mqtt_client_enqueue(client, pub_topic, json, 0, 1, retain, true) < 0) {
        pub_drop++;
        return false;
    }
    return true;
}

static void report_ota(const status_t *st, bool reconnect) {
    static char last_id[65], last_phase[40];
    static int last_percent;
    if (!*st->ota_id || (!reconnect && !strcmp(last_id, st->ota_id) && !strcmp(last_phase, st->ota) &&
                         st->progress / 10 == last_percent / 10)) {
        return;
    }
    const char *state = !strcmp(st->ota, "restarting") ? "restarting" :
                        (!strcmp(st->ota, "queued") || !strcmp(st->ota, "connecting") ||
                         !strcmp(st->ota, "downloading") || !strcmp(st->ota, "verifying")) ? "progress" : "error";
    char json[384];
    snprintf(json, sizeof json,
             "{\"v\":1,\"type\":\"ota\",\"device_id\":\"%s\",\"boot_id\":\"%s\",\"request_id\":\"%s\","
             "\"status\":\"%s\",\"phase\":\"%s\",\"progress\":%d}",
             cfg.device, boot, st->ota_id, state, st->ota, st->progress);
    if (publish(json, false)) {
        strcpy(last_id, st->ota_id);
        strcpy(last_phase, st->ota);
        last_percent = st->progress;
    }
}

void mqtt_task(void *arg) {
    if (!*cfg.host || !expand_topic(pub_topic, cfg.pub_topic, mac) ||
        !expand_topic(sub_topic, cfg.sub_topic, mac)) {
        vTaskDelete(NULL);
        return;
    }
    requests = xQueueCreate(8, sizeof(packet_t));
    replies = xQueueCreate(8, sizeof(outbound_t));
    service_t *s = heap_caps_calloc(1, sizeof *s, MALLOC_CAP_SPIRAM);
    if (s) {
        s->device = cfg.device;
        s->boot = boot;
        s->regions = &regions;
        s->start_ota = schedule_ota;
    }
    if (!requests || !replies || !s || xTaskCreate(commands, "commands", 11264, s, 7, NULL) != pdPASS) {
        ESP_LOGE("mqtt", "command task setup failed");
        if (requests) {
            vQueueDelete(requests);
        }
        if (replies) {
            vQueueDelete(replies);
        }
        free(s);
        vTaskDelete(NULL);
        return;
    }
    sensor_state_t old = WARMING;
    bool clock = false;
    int64_t next = 0, retry = 0;
    for (;;) {
        outbound_t msg;
        bool send = xQueueReceive(replies, &msg, pdMS_TO_TICKS(100)) == pdTRUE;
        lock();
        status_t st = status;
        int64_t now = ms();
        bool wifi = st.wifi, online = st.mqtt, sync = clock_valid(history, now);
        int64_t utc = sync ? now + history->offset : 0;
        sensor_state_t sensor = history->state;
        unlock();
        if (!client && wifi) {
            if (!begin_client()) {
                delay_ms(5000);
            }
        }
        if (client && wifi && !online && retry_subscription) {
            if (!retry) {
                retry = ms() + 10000;
            }
            if (ms() >= retry) {
                retry_subscription = false;
                // Re-create the session so a delayed DISCONNECT cannot cancel a reconnect.
                esp_mqtt_client_stop(client);
                esp_mqtt_client_destroy(client);
                client = NULL;
                retry = 0;
            }
        } else {
            retry = 0;
        }
        if (send) {
            if (!online || (msg.deadline && ms() >= msg.deadline)) {
                pub_drop++;
            } else {
                publish(msg.body, false);
            }
        }
        bool reconnect = online && atomic_exchange(&announce, false);
        if (online) {
            report_ota(&st, reconnect);
        }
        if (online && (reconnect || now >= next)) {
            wifi_ap_record_t ap;
            int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : st.rssi;
            char body[RESPONSE];
            bool sent = heartbeat_json(body, mac, cfg.name, version(), st.ip, rssi, now / 1000, utc,
                                       heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)) &&
                        publish(body, true);
            next = now + (sent ? 60000 : 1000);
        }
        // Keep thermal capabilities separate from the RS485-compatible heartbeat.
        if (online && (reconnect || sync != clock || sensor != old)) {
            char json[320];
            snprintf(json, sizeof json,
                     "{\"v\":1,\"type\":\"status\",\"device_id\":\"%s\",\"boot_id\":\"%s\",\"fw_version\":\"%s\","
                     "\"online\":true,\"sensor_state\":\"%s\",\"clock_synced\":%s,\"sample_hz\":8,"
                     "\"measure_modes\":[\"point\",\"avg\",\"min\",\"max\",\"all\"]}",
                     cfg.device, boot, version(), sensor_text(sensor), sync ? "true" : "false");
            publish(json, false);
            clock = sync;
            old = sensor;
        }
    }
}
