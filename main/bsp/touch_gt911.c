#include "touch_gt911.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"

#define GT911_ADDR          0x5D
#define GT911_REG_ID        0x8140
#define GT911_REG_STATUS    0x814E
#define GT911_REG_POINT1    0x8150

static const char *TAG = "gt911";

/* 16-bit register address, big endian, then a read of len bytes. */
static esp_err_t gt911_read_reg(gt911_t *tp, uint16_t reg, uint8_t *buf, size_t len)
{
    const uint8_t addr[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF)};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(tp->dev, addr, sizeof(addr), 100), TAG, "addr");
    return i2c_master_receive(tp->dev, buf, len, 100);
}

static esp_err_t gt911_write_reg(gt911_t *tp, uint16_t reg, uint8_t value)
{
    const uint8_t buf[3] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF), value};
    return i2c_master_transmit(tp->dev, buf, sizeof(buf), 100);
}

esp_err_t gt911_init(gt911_t *tp, i2c_master_bus_handle_t bus, uint32_t scl_hz, uint8_t addr)
{
    ESP_RETURN_ON_FALSE(tp != NULL && bus != NULL, ESP_ERR_INVALID_ARG, TAG, "args");

    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = scl_hz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &tp->dev), TAG, "add device");

    char id[4] = {0};
    esp_err_t err = gt911_read_reg(tp, GT911_REG_ID, (uint8_t *)id, 4);
    if (err != ESP_OK || id[0] != '9' || id[1] != '1' || id[2] != '1') {
        i2c_master_bus_rm_device(tp->dev);
        tp->dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    gt911_write_reg(tp, GT911_REG_STATUS, 0x00);
    ESP_LOGI(TAG, "controller at 0x%02X, product id \"%c%c%c\"", addr, id[0], id[1], id[2]);
    return ESP_OK;
}

esp_err_t gt911_poll(gt911_t *tp, int32_t *x, int32_t *y, bool *pressed)
{
    *pressed = false;

    uint8_t status = 0;
    ESP_RETURN_ON_ERROR(gt911_read_reg(tp, GT911_REG_STATUS, &status, 1), TAG, "status");

    /* Bit 7: a fresh frame is ready. Bits 0-3: number of points. */
    if ((status & 0x80) == 0) {
        return ESP_OK;
    }

    const uint8_t points = status & 0x0F;
    if (points > 0) {
        uint8_t point[8] = {0};
        if (gt911_read_reg(tp, GT911_REG_POINT1, point, sizeof(point)) == ESP_OK) {
            *x = (int32_t)((point[1] << 8) | point[0]);
            *y = (int32_t)((point[3] << 8) | point[2]);
            *pressed = true;
        }
    }

    /* Always clear the ready flag, otherwise the controller stops updating. */
    gt911_write_reg(tp, GT911_REG_STATUS, 0x00);
    return ESP_OK;
}
