#include "app.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define UUID(n)                                                                                              \
    BLE_UUID128_DECLARE(0xff, 0xee, 0xdd, 0xcc, 0xbb, 0xaa, 0x01, 0x9f, 0x5e, 0x4d, 0x3c, 0x2b, n, 0x1a,     \
                        0x7f, 0x8e)
static uint16_t state_handle;
static uint8_t own_addr;
static char state[64] = "IDLE";
static int repeats;
static atomic_bool running;

void ble_notify(const char *text) {
    lock();
    strlcpy(state, text, sizeof state);
    repeats = 3;
    unlock();
}
static void notifier(void *arg) {
    for (;;) {
        delay_ms(100);
        lock();
        bool send = running && repeats > 0;
        if (send) {
            repeats--;
        }
        unlock();
        if (send) {
            ble_gatts_chr_updated(state_handle);
        }
    }
}

static int access_attr(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg) {
    if (ctx->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t n = OS_MBUF_PKTLEN(ctx->om);
        char b[98];
        if (n > 97 || os_mbuf_copydata(ctx->om, 0, n, b) || memchr(b, 0, n)) {
            goto invalid;
        }
        b[n] = 0;
        char *sep = strchr(b, '|');
        if (!sep || sep == b || sep - b > 32 || strlen(sep + 1) > 64) {
            goto invalid;
        }
        *sep = 0;
        credentials_t c = {0};
        strcpy(c.ssid, b);
        strcpy(c.password, sep + 1);
        lock();
        bool open = ms() < status.pairing_until;
        unlock();
        if (!open) {
            ble_notify("FAILED,LOCKED");
        } else if (!provision(&c, true)) {
            ble_notify("FAILED,BUSY");
        }
        return 0;
    invalid:
        ble_notify("FAILED,INVALID_CREDENTIALS");
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    if (attr == state_handle) {
        lock();
        int rc = os_mbuf_append(ctx->om, state, strlen(state));
        unlock();
        return rc ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    cJSON *o = device_info();
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    int rc = (!json || strlen(json) > 512 || os_mbuf_append(ctx->om, json, strlen(json)))
                 ? BLE_ATT_ERR_INSUFFICIENT_RES
                 : 0;
    cJSON_free(json);
    return rc;
}

static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = UUID(1),
     .characteristics =
         (struct ble_gatt_chr_def[]){
             {.uuid = UUID(2),
              .access_cb = access_attr,
              .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
             {.uuid = UUID(3),
              .access_cb = access_attr,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
              .val_handle = &state_handle},
             {.uuid = UUID(4), .access_cb = access_attr, .flags = BLE_GATT_CHR_F_READ},
             {0}}},
    {0}};
static void advertise(void);
static int gap_event(struct ble_gap_event *e, void *arg) {
    if (e->type == BLE_GAP_EVENT_DISCONNECT || e->type == BLE_GAP_EVENT_ADV_COMPLETE ||
        (e->type == BLE_GAP_EVENT_CONNECT && e->connect.status)) {
        advertise();
    }
    return 0;
}
static void advertise(void) {
    struct ble_hs_adv_fields ad = {.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
                                   .name = (uint8_t *)ble_name,
                                   .name_len = strlen(ble_name),
                                   .name_is_complete = 1};
    struct ble_hs_adv_fields scan = {
        .uuids128 = (ble_uuid128_t *)services[0].uuid, .num_uuids128 = 1, .uuids128_is_complete = 1};
    struct ble_gap_adv_params params = {.conn_mode = BLE_GAP_CONN_MODE_UND,
                                        .disc_mode = BLE_GAP_DISC_MODE_GEN};
    if (ble_gap_adv_set_fields(&ad) || ble_gap_adv_rsp_set_fields(&scan) ||
        ble_gap_adv_start(own_addr, NULL, BLE_HS_FOREVER, &params, gap_event, NULL)) {
        ESP_LOGE("ble", "advertising failed");
    }
}
static void synced(void) {
    if (ble_hs_id_infer_auto(0, &own_addr) == 0) {
        running = true;
        advertise();
    }
}
static void host(void *arg) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}
void ble_start(void) {
    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE("ble", "init failed");
        return;
    }
    ble_hs_cfg.sync_cb = synced;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_svc_gap_device_name_set(ble_name) || ble_gatts_count_cfg(services) ||
        ble_gatts_add_svcs(services)) {
        ESP_LOGE("ble", "service failed");
        return;
    }
    nimble_port_freertos_init(host);
    task(notifier, "notify", 3072, 3);
}
