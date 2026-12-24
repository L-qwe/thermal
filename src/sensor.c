#include "app.h"
#include "board.h"
#include "MLX90642.h"
#include "driver/i2c_master.h"

#define ADDR SA_90642_DEFAULT
static i2c_master_bus_handle_t bus;
static i2c_master_dev_handle_t dev;
static uint8_t bytes[2 * (PIXELS + 1)];
static uint16_t raw[PIXELS];
static uint16_t defects[4];
static frame_t next;

static int transfer(esp_err_t err) {
    if (err == ESP_OK) {
        return 0;
    }
    last_i2c = err;
    return err == ESP_ERR_TIMEOUT ? -MLX90642_TIMEOUT_ERR : -MLX90642_NACK_ERR;
}

int MLX90642_I2CRead(uint8_t addr, uint16_t reg, uint16_t words, uint16_t *out) {
    if (addr != ADDR || !words || words > PIXELS + 1) {
        return -MLX90642_INVAL_VAL_ERR;
    }
    uint8_t cmd[] = {reg >> 8, reg};
    int ret = transfer(i2c_master_transmit_receive(dev, cmd, 2, bytes, words * 2, 60));
    if (ret < 0) {
        memset(out, 0, words * 2);
        return ret;
    }
    for (int i = 0; i < words; i++) {
        out[i] = (bytes[2 * i] << 8) | bytes[2 * i + 1];
    }
    return 0;
}

static int send_cmd(uint8_t addr, const uint8_t *data, int len) {
    return addr == ADDR ? transfer(i2c_master_transmit(dev, data, len, 60)) : -MLX90642_INVAL_VAL_ERR;
}
int MLX90642_Config(uint8_t addr, uint16_t reg, uint16_t val) {
    uint8_t data[] = {0x3a, 0x2e, reg >> 8, reg, val >> 8, val};
    return send_cmd(addr, data, sizeof data);
}
int MLX90642_I2CCmd(uint8_t addr, uint16_t cmd) {
    uint8_t data[] = {0x01, 0x80, cmd >> 8, cmd};
    return send_cmd(addr, data, sizeof data);
}
int MLX90642_WakeUp(uint8_t addr) {
    uint8_t data[] = {0x57};
    return send_cmd(addr, data, 1);
}
void MLX90642_Wait_ms(uint16_t time_ms) {
    delay_ms(time_ms + 1);
}

static bool connect_sensor(void) {
    i2c_master_bus_config_t pins = {.i2c_port = I2C_NUM_0,
                                    .sda_io_num = PIN_SDA,
                                    .scl_io_num = PIN_SCL,
                                    .clk_source = I2C_CLK_SRC_DEFAULT,
                                    .glitch_ignore_cnt = 7};
    i2c_device_config_t params = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = ADDR, .scl_speed_hz = 400000};
    if (transfer(i2c_new_master_bus(&pins, &bus)) || transfer(i2c_master_probe(bus, ADDR, 60)) ||
        transfer(i2c_master_bus_add_device(bus, &params, &dev))) {
        return false;
    }
    uint16_t id[4];
    uint8_t fw[3];
    if (MLX90642_GetID(ADDR, id) || MLX90642_GetFWver(ADDR, fw) ||
        MLX90642_I2CRead(ADDR, 0xf078, 4, defects)) {
        return false;
    }
    int mode = MLX90642_GetMeasMode(ADDR), rate = MLX90642_GetRefreshRate(ADDR),
        format = MLX90642_GetOutputFormat(ADDR);
    next.profile = active_profile();
    if (next.profile && next.profile->emissivity_milli != 1000) {
        int16_t emissivity;
        if (MLX90642_GetEmissivity(ADDR, &emissivity) || emissivity != 0x4000) {
            ESP_LOGE("mlx", "Software compensation requires sensor emissivity 1.000");
            return false;
        }
    }
    ESP_LOGI("mlx", "ID %04x%04x%04x%04x FW %u.%u.%u mode=%d rate=%d format=%d", id[0], id[1], id[2], id[3],
             fw[0], fw[1], fw[2], mode, rate, format);
    return mode == MLX90642_CONT_MEAS_MODE && rate == MLX90642_REF_RATE_8HZ &&
           format == MLX90642_TEMPERATURE_OUTPUT && MLX90642_Init(ADDR) == 0;
}

void sensor_task(void *arg) {
    int backoff = 500;
    for (;;) {
        while (ota_active) {
            delay_ms(25);
        }
        if (connect_sensor()) {
            int errors = 0, good = 0;
            int64_t last = ms();
            while (ms() - last < 500 && errors < 3) {
                if (ota_active) {
                    do {
                        delay_ms(25);
                    } while (ota_active);
                    last = ms();
                    good = errors = 0;
                    continue;
                }
                int ready = MLX90642_IsReadWindowOpen(ADDR);
                if (ready == 1) {
                    next.mono = ms();
                    lock();
                    next.generation = clock_valid(history, next.mono) ? history->generation : 0;
                    next.utc = next.generation ? next.mono + history->offset : 0;
                    unlock();
                    uint16_t flags = 0;
                    if (MLX90642_GetImage(ADDR, raw) ||
                        MLX90642_I2CRead(ADDR, MLX90642_FLAGS_ADDRESS, 1, &flags)) {
                        ready = -1;
                    } else if ((flags & (MLX90642_FLAGS_BUSY_MASK | MLX90642_FLAGS_READY_MASK)) ||
                               ms() - next.mono > 60) {
                        missed++;
                        good = 0;
                    } else {
                        sensor_to_thermal(&next, raw, defects, cfg.flip_x, cfg.flip_y);
                        bool valid = false;
                        for (int i = 0; i < 96; i++) {
                            valid |= next.valid[i] != 0;
                        }
                        if (valid) {
                            next.seq++;
                            errors = 0;
                            last = ms();
                            good++;
                            lock();
                            if (ota_active) {
                                unlock();
                                continue;
                            }
                            if (good == 1 && history->state == FAULT) {
                                history->count = 0;
                            }
                            if (next.profile && next.mono < next.profile->warmup * 1000) {
                                history->state = WARMING;
                                unlock();
                                continue;
                            }
                            push_frame(history, &next);
                            if (good >= 2) {
                                history->state = READY;
                                backoff = 500;
                            }
                            unlock();
                        } else {
                            ready = -1;
                        }
                    }
                }
                if (ready < 0) {
                    errors++;
                    drops++;
                    good = 0;
                }
                delay_ms(5);
            }
        }
        lock();
        history->state = ota_active ? PAUSED : FAULT;
        unlock();
        if (dev) {
            i2c_master_bus_rm_device(dev);
            dev = NULL;
        }
        if (bus) {
            i2c_master_bus_reset(bus);
            i2c_del_master_bus(bus);
            bus = NULL;
        }
        ESP_LOGW("mlx", "sensor unavailable, retry in %d ms", backoff);
        delay_ms(backoff);
        backoff = backoff < 2500 ? backoff * 2 : 5000;
    }
}
