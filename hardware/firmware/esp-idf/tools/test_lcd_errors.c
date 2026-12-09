/* Actual driver/LCD sources are linked separately; only IDF boundaries are fake. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "i2c_driver.h"
#include "lcd.h"
#include "freertos/task.h"

struct host_bus { bool active; int port; };
struct host_device { bool active; struct host_bus *bus; uint16_t address; };
static struct host_bus host_buses[I2C_NUM_MAX];
static struct host_device devices[I2C_NUM_MAX];
static unsigned adds, removes, probes, writes, deletes, creates, fail_write;
static esp_err_t bus_error, attach_error;
static bool absent;
static int64_t now_us = 5000000;
static uint8_t trace[256];
static i2c_master_dev_handle_t last_device;

const char *esp_err_to_name(esp_err_t error) { (void)error; return "host error"; }
int64_t esp_timer_get_time(void) { return now_us; }
void esp_rom_delay_us(unsigned us) { (void)us; }
void vTaskDelay(TickType_t ticks) { (void)ticks; }

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config,
                           i2c_master_bus_handle_t *out) {
    ++creates;
    if (bus_error) return bus_error;
    struct host_bus *bus = &host_buses[config->i2c_port];
    assert(!bus->active);
    bus->active = true;
    bus->port = config->i2c_port;
    *out = bus;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus) {
    assert(bus->active && !devices[bus->port].active);
    bus->active = false;
    ++deletes;
    return ESP_OK;
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int timeout) {
    assert(bus->active && timeout > 0);
    ++probes;
    return !absent && address == 0x27 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus,
                                 const i2c_device_config_t *config,
                                 i2c_master_dev_handle_t *out) {
    assert(bus->active);
    ++adds;
    if (attach_error) return attach_error;
    struct host_device *device = &devices[bus->port];
    assert(!device->active);
    assert(config->dev_addr_length == I2C_ADDR_BIT_LEN_7);
    assert(config->scl_speed_hz == 100000);
    *device = (struct host_device){true, bus, config->device_address};
    *out = device;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t device) {
    assert(device->active && device->bus->active);
    device->active = false;
    ++removes;
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t device, const uint8_t *data,
                            size_t length, int timeout) {
    assert(device->active && device->bus->active && device->address == 0x27);
    assert(timeout == 20 && length == 3);
    assert((data[0] & 0x0e) == 0x08); /* backlight on, RW/enable low */
    assert(data[1] == (uint8_t)(data[0] | 0x04) && data[2] == data[0]);
    assert(writes < sizeof(trace));
    trace[writes++] = data[0];
    last_device = device;
    return writes == fail_write ? ESP_ERR_TIMEOUT : ESP_OK;
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t device, uint8_t *data,
                           size_t length, int timeout) {
    (void)device; (void)data; (void)length; (void)timeout;
    assert(!"unexpected receive");
    return ESP_FAIL;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t device,
                                   const uint8_t *tx, size_t tx_length,
                                   uint8_t *rx, size_t rx_length, int timeout) {
    (void)device; (void)tx; (void)tx_length; (void)rx; (void)rx_length; (void)timeout;
    assert(!"unexpected transmit/receive");
    return ESP_FAIL;
}

static void teardown(int port) {
    unsigned old_removes = removes, old_deletes = deletes;
    assert(i2c_driver_deinit(port) == ESP_OK);
    assert(removes == old_removes + 1 && deletes == old_deletes + 1);
    assert(i2c_driver_deinit(port) == ESP_ERR_INVALID_STATE);
    assert(removes == old_removes + 1 && deletes == old_deletes + 1);
}

static void persistent(void) {
    for (int port = 0; port < I2C_NUM_MAX; ++port) {
        const i2c_driver_config_t config = {port, 8, 9, 100000, true};
        assert(i2c_driver_init(&config) == ESP_OK);
        assert(i2c_driver_attach(port, 0x27) == ESP_OK);
        for (int repeat = 0; repeat < 5; ++repeat)
            assert(i2c_driver_attach(port, 0x27) == ESP_OK);
        assert(i2c_driver_attach(port, 0x3f) == ESP_ERR_INVALID_STATE);
        assert(devices[port].address == 0x27);
    }
    assert(adds == I2C_NUM_MAX && removes == 0);
    for (int port = 0; port < I2C_NUM_MAX; ++port) teardown(port);
}

static void recovery(unsigned failed_nibble) {
    static const uint8_t initialization[] = {
        0x38, 0x38, 0x38, 0x28, /* restore nibble alignment */
        0x28, 0x88, 0x08, 0x88, 0x08, 0x18, 0x08, 0x68, 0x08, 0xc8
    };
    lcd_init();
    assert(lcd_get_status() == ESP_OK && lcd_begin_update());
    assert(writes == sizeof(initialization));
    assert(memcmp(trace, initialization, sizeof(initialization)) == 0);
    i2c_master_dev_handle_t original = last_device;
    lcd_init();
    lcd_print("AB");
    lcd_print("CD");
    assert(writes == sizeof(initialization) + 8 && adds == 1 && removes == 0);
    unsigned start = writes, old_probes = probes, old_creates = creates;
    fail_write = start + failed_nibble;
    lcd_print("XYZ");
    assert(writes == fail_write && lcd_get_status() == ESP_ERR_TIMEOUT);
    assert(trace[start] == 0x59); /* X high nibble, RS asserted */
    if (failed_nibble == 2) assert(trace[start + 1] == 0x89);
    lcd_print("discard");
    lcd_send_command(0x01);
    assert(!lcd_begin_update() && writes == fail_write);
    now_us += 999999;
    assert(!lcd_begin_update());
    lcd_print("still suppressed");
    assert(writes == fail_write);
    ++now_us; /* exactly 1 second after the failed transfer */
    assert(lcd_begin_update() && lcd_get_status() == ESP_OK);
    assert(writes == fail_write + sizeof(initialization));
    assert(memcmp(trace + fail_write, initialization, sizeof(initialization)) == 0);
    assert(last_device == original && adds == 1 && removes == 0);
    assert(probes == old_probes && creates == old_creates);
    lcd_print("OK");
    assert(writes == fail_write + sizeof(initialization) + 4);
    assert(adds == 1 && removes == 0 && last_device == original);
    teardown(I2C_NUM_0);
}

static void unavailable(const char *scenario) {
    if (strcmp(scenario, "unavailable-bus") == 0) bus_error = ESP_FAIL;
    else if (strcmp(scenario, "unavailable-device") == 0) absent = true;
    else attach_error = ESP_ERR_NO_MEM;
    lcd_print("before init");
    lcd_send_command(0x01);
    assert(!lcd_begin_update());
    lcd_init();
    assert(lcd_get_status() == (bus_error ? bus_error : absent ? ESP_ERR_NOT_FOUND : attach_error));
    unsigned old_probes = probes, old_adds = adds, old_creates = creates;
    for (int repeat = 0; repeat < 3; ++repeat) {
        now_us += 2000000;
        assert(!lcd_begin_update());
        lcd_print("unavailable");
        lcd_print(NULL);
        lcd_send_command(0x01);
    }
    assert(writes == 0 && removes == 0);
    assert(probes == old_probes && adds == old_adds && creates == old_creates);
    if (!bus_error) assert(i2c_driver_deinit(I2C_NUM_0) == ESP_OK);
    assert(removes == 0);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (strcmp(argv[1], "persistent") == 0) persistent();
    else if (strcmp(argv[1], "first-nibble") == 0) recovery(1);
    else if (strcmp(argv[1], "second-nibble") == 0) recovery(2);
    else {
        assert(strcmp(argv[1], "unavailable-bus") == 0 ||
               strcmp(argv[1], "unavailable-device") == 0 ||
               strcmp(argv[1], "unavailable-attachment") == 0);
        unavailable(argv[1]);
    }
    printf("PASS: %s\n", argv[1]);
    return 0;
}
