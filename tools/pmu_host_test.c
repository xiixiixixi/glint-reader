#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "freertos/task.h"
#include "read_pico_pmu.h"

static uint8_t battery[PMU_QUICK_BATTERY_SIZE];
static pmu_event_t events[PMU_EVENT_FIFO_DEPTH];
static uint8_t event_count, last_reg;
static int failed_reg = -1;
static unsigned reads[256], acks, now;
static pmu_frame_t command;

static void put16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static void checksum(uint8_t* payload, size_t size) {
    put16(payload + size - 2, pmu_crc16_ccitt_false(payload, size - 2));
}
static void set_battery(uint16_t mv, uint16_t soc, uint8_t charge, uint8_t flags) {
    put16(battery, mv);
    put16(battery + 2, soc);
    battery[4] = charge;
    battery[5] = flags;
    checksum(battery, sizeof(battery));
}
static void enqueue(uint8_t type, uint16_t id) {
    assert(event_count < PMU_EVENT_FIFO_DEPTH);
    pmu_event_t event = { .event_id = id, .type = type };
    checksum((uint8_t*)&event, sizeof(event));
    events[event_count++] = event;
}

static esp_err_t read_register(uint8_t reg, uint8_t* dst, size_t n) {
    reads[reg]++;
    if (failed_reg == reg) return ESP_FAIL;
    memset(dst, 0, n);
    switch (reg) {
        case PMU_REG_IDENTITY:
            assert(n == PMU_IDENTITY_SIZE);
            memcpy(dst, "PMU1", 4);
            checksum(dst, n);
            break;
        case PMU_REG_STATUS:
            assert(n == PMU_STATUS_SIZE);
            dst[2] = PMU_PWR_RUNNING;
            checksum(dst, n);
            break;
        case PMU_REG_RESPONSE: {
            pmu_frame_t response = { .magic = PMU_FRAME_MAGIC, .sequence = command.sequence };
            assert(n == sizeof(response));
            memcpy(dst, &response, n);
            checksum(dst, n);
            break;
        }
        case PMU_REG_EVENT_COUNT:
            assert(n == 1);
            dst[0] = event_count;
            break;
        case PMU_REG_EVENT_PEEK:
            assert(event_count > 0 && n == sizeof(events[0]));
            memcpy(dst, events, n);
            break;
        case PMU_REG_QUICK_BATTERY:
            assert(n == sizeof(battery));
            memcpy(dst, battery, n);
            break;
        default: assert(0 && "unexpected register");
    }
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(void* dev, const uint8_t* tx, size_t tx_len,
                                      uint8_t* rx, size_t rx_len, int timeout) {
    (void)dev; (void)timeout;
    assert(tx_len == 1);
    return read_register(tx[0], rx, rx_len);
}
esp_err_t i2c_master_transmit(void* dev, const uint8_t* data, size_t len, int timeout) {
    (void)dev; (void)timeout;
    last_reg = data[0];
    if (len == 1) return ESP_OK;
    if (last_reg == PMU_REG_COMMAND) {
        assert(len == 1 + sizeof(command));
        memcpy(&command, data + 1, sizeof(command));
    } else {
        assert(last_reg == PMU_REG_EVENT_ACK && len == 5 && event_count > 0);
        assert(events[0].event_id == (data[1] | (data[2] << 8)));
        assert(pmu_crc16_ccitt_false(data + 1, 2) == (data[3] | (data[4] << 8)));
        memmove(events, events + 1, --event_count * sizeof(events[0]));
        acks++;
    }
    return ESP_OK;
}
esp_err_t i2c_master_receive(void* dev, uint8_t* data, size_t len, int timeout) {
    (void)dev; (void)timeout;
    return read_register(last_reg, data, len);
}
esp_err_t i2c_master_bus_reset(void* bus) { (void)bus; return ESP_OK; }
esp_err_t i2c_master_bus_add_device(void* bus, const i2c_device_config_t* cfg, void** dev) {
    (void)cfg; *dev = bus; return ESP_OK;
}
esp_err_t i2c_master_bus_rm_device(void* dev) { (void)dev; return ESP_OK; }
void vTaskDelay(int ticks) { now += (unsigned)ticks; }
TickType_t xTaskGetTickCount(void) { return now; }
void esp_rom_delay_us(unsigned usec) { (void)usec; }

static void test_battery(void) {
    pmu_battery_t b;
    assert(read_pico_pmu_read_battery(NULL) == ESP_ERR_INVALID_ARG);
    memset(reads, 0, sizeof(reads));
    for (int charge = PMU_CHARGE_UNKNOWN; charge <= PMU_CHARGE_FAULT; charge++) {
        set_battery(3800, 765, (uint8_t)charge, 3);
        assert(read_pico_pmu_read_battery(&b) == ESP_OK);
        assert(b.percent == 77 && b.millivolts == 3800 && b.charge_state == charge);
    }
    assert(reads[PMU_REG_QUICK_BATTERY] == 5);
    assert(!reads[PMU_REG_STATUS] && !reads[PMU_REG_IDENTITY] && !reads[PMU_REG_EVENT_COUNT]);
    set_battery(3800, 0, PMU_CHARGE_NOT_CHARGING, 2);
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == 0 && !b.millivolts);
    set_battery(4180, 1000, PMU_CHARGE_FULL_INFERRED, 3);
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == 100);
    set_battery(4000, 500, PMU_CHARGE_CHARGING, 5);
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == -1 && b.millivolts == 4000);
    assert(b.charge_state == PMU_CHARGE_CHARGING);
    set_battery(0, UINT16_MAX, 255, 3);
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == -1 && !b.millivolts);
    assert(b.charge_state == PMU_CHARGE_UNKNOWN);
    set_battery(5000, 1001, PMU_CHARGE_UNKNOWN, 3);
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == -1 && !b.millivolts);

    set_battery(3800, 600, PMU_CHARGE_CHARGING, 7);
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == 60);
    battery[7] ^= 1;
    assert(read_pico_pmu_read_battery(&b) == ESP_ERR_INVALID_CRC);
    assert(b.percent == -1 && !b.millivolts && b.charge_state == PMU_CHARGE_UNKNOWN);
    assert(read_pico_pmu_get()->qb_flags == 0 && read_pico_pmu_get()->qb_soc == UINT16_MAX);
    failed_reg = PMU_REG_QUICK_BATTERY;
    assert(read_pico_pmu_read_battery(&b) == ESP_FAIL && b.percent == -1);
    failed_reg = -1;
    battery[7] ^= 1;
    assert(read_pico_pmu_read_battery(&b) == ESP_OK && b.percent == 60);
}

static void test_keys(void) {
    memset(reads, 0, sizeof(reads));
    for (unsigned tick = 100; tick <= 1000; tick += 100) {
        now = tick;
        assert(!read_pico_pmu_take_key_short());
    }
    assert(reads[PMU_REG_EVENT_COUNT] == 10 && reads[PMU_REG_STATUS] == 1);
    assert(!reads[PMU_REG_EVENT_PEEK] && !reads[PMU_REG_QUICK_BATTERY] && !reads[PMU_REG_IDENTITY]);
    enqueue(PMU_EVT_KEY_DOWN, 10);
    enqueue(PMU_EVT_KEY_SHORT, 11);
    failed_reg = PMU_REG_EVENT_COUNT;
    assert(!read_pico_pmu_take_key_short() && !acks);
    failed_reg = -1;
    events[0].crc16 ^= 1;
    assert(!read_pico_pmu_take_key_short() && !acks);
    events[0].crc16 ^= 1;
    assert(read_pico_pmu_take_key_short() && acks == 2 && !event_count);
    assert(!read_pico_pmu_take_key_short() && !read_pico_pmu_get()->event_ok);
    enqueue(PMU_EVT_KEY_DOWN, 12);
    assert(!read_pico_pmu_take_key_short() && acks == 3);
    enqueue(PMU_EVT_KEY_DOWN, 13);
    assert(read_pico_pmu_take_key_wakeup() && acks == 4);
}

int main(void) {
    pmu_battery_t b;
    assert(read_pico_pmu_read_battery(&b) == ESP_ERR_INVALID_STATE && b.percent == -1);
    read_pico_pmu_config_t config = READ_PICO_PMU_CONFIG_DEFAULT();
    set_battery(3800, 600, PMU_CHARGE_NOT_CHARGING, 3);
    assert(read_pico_pmu_init(&config, &config) == ESP_OK);
    test_battery();
    test_keys();
    assert(read_pico_pmu_deinit() == ESP_OK);
    assert(read_pico_pmu_read_battery(&b) == ESP_ERR_INVALID_STATE && b.percent == -1);
    puts("PMU battery decoding, invalid reads, idle polling and queued keys PASS");
}
