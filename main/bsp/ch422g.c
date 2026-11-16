/*
 * I/O expander driver.
 *
 * Two chips are supported because Waveshare ships both on 7" boards that look
 * identical from the outside:
 *
 *   CH422G    write-only latch: 0x24 enables the outputs, 0x38 takes the byte.
 *   PCA9554   register file:    0x03 = configuration, 0x01 = output port.
 *   PCA9555   register file:    0x06 = config port 0, 0x02 = output port 0.
 *
 * On the ESP32-S3-Touch-LCD-7C the expander is a PCA9554-class part and it also
 * owns the panel reset and panel power, so it has to come up before the LCD.
 */
#include "ch422g.h"

#include <string.h>

#include "board_config.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#if CONFIG_MONITOR_I2C_SWEEP
#include "i2c_sweep.h"
#endif

static const char *TAG = "ch422g";

static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev_mode;
static i2c_master_dev_handle_t s_dev_out;
static uint16_t s_latch;

#if CONFIG_MONITOR_EXPANDER_IOEXT16
#endif

/* ------------------------------------------------------------------------- */
/* Raw helpers                                                                */
/* ------------------------------------------------------------------------- */
/* Byte-wide writes only belong to the CH422G layout (0x24 mode / 0x38 latch);
   the 16-bit IO extension writes through reg_write(). */
#if !CONFIG_MONITOR_EXPANDER_IOEXT16
static esp_err_t write_byte(i2c_master_dev_handle_t dev, uint8_t value)
{
    return i2c_master_transmit(dev, &value, 1, 100);
}
#endif

static esp_err_t reg_write(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    const uint8_t buf[2] = {reg, value};
    return i2c_master_transmit(dev, buf, sizeof(buf), 100);
}

static esp_err_t reg_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *value)
{
    /* Register select and data read as two transactions: these expanders keep a
       register pointer, and a repeated START makes some of them return stale
       data from the previous transaction. */
    esp_err_t err = i2c_master_transmit(dev, &reg, 1, 100);
    if (err != ESP_OK) {
        return err;
    }
    return i2c_master_receive(dev, value, 1, 100);
}

/* Before claiming the bus, look at the pins as plain inputs. Two high lines mean
   the bus is idle and something simply is not answering; a low line means the bus
   is being held down (short, unpowered expander, or a slave stuck mid-byte). */
static void log_line_levels(void)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << BSP_I2C_SDA_GPIO) | (1ULL << BSP_I2C_SCL_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&cfg) != ESP_OK) {
        return;
    }
    esp_rom_delay_us(5000);
    const int sda = gpio_get_level(BSP_I2C_SDA_GPIO);
    const int scl = gpio_get_level(BSP_I2C_SCL_GPIO);
    ESP_LOGI(TAG, "idle line levels before claiming bus: SDA=%d SCL=%d", sda, scl);
    if (sda == 0 || scl == 0) {
        ESP_LOGE(TAG, "an I2C line is held low: check the panel ribbon and the bus pull-ups");
    }
}

/* A silent expander is either absent, mis-addressed or not ACKing in time. Log
   whatever else is on the bus so the next failure names the real cause. */
static void scan_bus(void)
{
    int found = 0;
    ESP_LOGW(TAG, "scanning I2C bus (SDA%d/SCL%d)", BSP_I2C_SDA_GPIO, BSP_I2C_SCL_GPIO);
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(s_bus, addr, 50) == ESP_OK) {
            ESP_LOGW(TAG, "  ACK from 0x%02X", addr);
            found++;
        }
    }
    if (found == 0) {
        ESP_LOGE(TAG, "no I2C devices answered at all");
#if CONFIG_MONITOR_I2C_SWEEP
        static const uint8_t addrs[] = {0x20, 0x24, 0x38, 0x5D};
        i2c_sweep_run(addrs, sizeof(addrs));
#endif
    }
}

#if CONFIG_MONITOR_EXPANDER_IOEXT16
/* A PCA9554 has four registers (0,1,2,3); a PCA9555 has eight, duplicating every
   port function per port. Driving a 9555 with 9554 register numbers leaves all
   pins as inputs, so the panel stays dark even though every write "succeeds".
   Kept for bring-up: nothing calls it in a normal build, so call it by hand when
   a panel reports success and stays dark. */
static void __attribute__((unused)) probe_register_map(i2c_master_dev_handle_t dev)
{
    ESP_LOGW(TAG, "probing expander register map (0x5A pattern):");
    for (uint8_t reg = 0; reg < 8; reg++) {
        uint8_t back = 0;
        if (reg_write(dev, reg, 0x5A) != ESP_OK) {
            ESP_LOGW(TAG, "  reg 0x%02X: write NAK", reg);
            continue;
        }
        if (reg_read(dev, reg, &back) != ESP_OK) {
            ESP_LOGW(TAG, "  reg 0x%02X: read NAK", reg);
            continue;
        }
        ESP_LOGW(TAG, "  reg 0x%02X -> 0x%02X %s", reg, back,
                 (back == 0x5A) ? "writable" : "read-only");
    }
}

/* Cycle one output at a time so the backlight pin can be identified by eye.
   Neither register layout is trusted here: the config and output registers of
   both the 9554 and the 9555 map are written, so whichever the chip honours is
   the one that drives the pins. EXIO5 (panel power) is held high throughout so a
   bit is never judged against an unpowered panel. */
#endif /* CONFIG_MONITOR_EXPANDER_IOEXT16 */

/* ------------------------------------------------------------------------- */
/* Init                                                                       */
/* ------------------------------------------------------------------------- */
esp_err_t ch422g_init(i2c_master_bus_handle_t *bus_out)
{
    if (s_dev_out != NULL) {
        if (bus_out) {
            *bus_out = s_bus;
        }
        return ESP_OK;
    }

    log_line_levels();

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = BSP_I2C_PORT,
        .sda_io_num = BSP_I2C_SDA_GPIO,
        .scl_io_num = BSP_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_cfg, &s_bus), TAG, "i2c bus");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        /* 100 kHz: this bus has no external pull-ups behind the ribbon and both
           the expander and the GT911 NACK at 400 kHz. */
        .scl_speed_hz = CH422G_I2C_FREQ_HZ,
    };

#if CONFIG_MONITOR_EXPANDER_IOEXT16
    dev_cfg.device_address = CONFIG_MONITOR_EXPANDER_ADDR;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev_mode), TAG, "add expander");
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev_out), TAG, "add expander");

    if (reg_write(s_dev_mode, 0x02, 0xFF) != ESP_OK) {
        ESP_LOGE(TAG, "expander at 0x%02X did not acknowledge", CONFIG_MONITOR_EXPANDER_ADDR);
        scan_bus();
        return ESP_ERR_INVALID_STATE;
    }

    /* Identified by behaviour, not by a datasheet: the output port is 0x02 (it
       reads back what is written, while 0x01 does not) and the direction
       registers are 0x06/0x07 — the PCA9555 layout, 16 bits across two ports.
       Writing the PCA9554 layout leaves every pin an input, hence a dark panel. */
    /* Official map: 0x02 = direction (1 = output) as two bytes, 0x03 = pin states.
       All 16 pins are outputs; IO3 (speaker amp) is then driven low. */
    const uint8_t all_outputs[3] = {0x02, 0xFF, 0xFF};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(s_dev_mode, all_outputs, sizeof(all_outputs), 100),
                        TAG, "direction");

    /* Panel rail on, reset released, touch released, backlight on, SD deselected,
       amplifier off. */
    /* Vendor default is all-high; keep the amplifier muted so the speaker does not
       pop, and leave the touch reset released. */
    s_latch = 0xFFFF & ~(1u << BSP_EXP_PA_CTRL);
    ESP_RETURN_ON_ERROR(ch422g_write_latch(s_latch), TAG, "drive outputs");

    ESP_LOGI(TAG, "expander at 0x%02X ready on SDA%d/SCL%d, outputs 0x%04X "
                  "(RST=EXIO%d CTP=EXIO%d DISP=EXIO%d VDD=EXIO%d)",
             CONFIG_MONITOR_EXPANDER_ADDR, BSP_I2C_SDA_GPIO, BSP_I2C_SCL_GPIO,
             s_latch, BSP_EXP_LCD_RST, BSP_EXP_TOUCH_RST, BSP_EXP_BACKLIGHT, BSP_EXP_LCD_VDD_EN);
#else
    dev_cfg.device_address = CH422G_ADDR_MODE;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev_mode), TAG, "add 0x24");

    dev_cfg.device_address = CH422G_ADDR_OUTPUT;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev_out), TAG, "add 0x38");

    esp_err_t err = write_byte(s_dev_mode, 0x01);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "expander did not acknowledge: %s", esp_err_to_name(err));
        scan_bus();
        return err;
    }

    s_latch = 0x00;
    ESP_RETURN_ON_ERROR(ch422g_write_latch(s_latch), TAG, "clear latch");
    ESP_LOGI(TAG, "CH422G ready on SDA%d/SCL%d", BSP_I2C_SDA_GPIO, BSP_I2C_SCL_GPIO);
#endif

    if (bus_out) {
        *bus_out = s_bus;
    }
    return ESP_OK;
}

i2c_master_bus_handle_t ch422g_bus(void)
{
    return s_bus;
}

esp_err_t ch422g_write_latch(uint16_t value)
{
    if (s_dev_out == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
#if CONFIG_MONITOR_EXPANDER_IOEXT16
    /* Waveshare's 16-bit IO extension: register 0x03 carries the pin states as
       two bytes, low byte first. Register 0x02 is the direction mask. */
    const uint8_t buf[3] = {0x03, (uint8_t)(value & 0xFF), (uint8_t)(value >> 8)};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(s_dev_out, buf, sizeof(buf), 100), TAG, "io output");
#else
    ESP_RETURN_ON_ERROR(write_byte(s_dev_out, (uint8_t)value), TAG, "latch write");
#endif
    s_latch = value;
    return ESP_OK;
}

uint16_t ch422g_latch(void)
{
    return s_latch;
}

esp_err_t ch422g_set_exio(uint8_t exio, bool level)
{
    if (exio > 7) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t next = level ? (s_latch | (1u << exio)) : (s_latch & ~(1u << exio));
    return ch422g_write_latch(next);
}

esp_err_t ch422g_backlight(bool on)
{
    const uint8_t bit = CONFIG_MONITOR_EXPANDER_BACKLIGHT_BIT;
    const uint8_t next = on ? (s_latch | (1u << bit)) : (s_latch & ~(1u << bit));
    return ch422g_write_latch(next);
}

esp_err_t ch422g_touch_reset(bool released)
{
    return ch422g_set_exio(CONFIG_MONITOR_EXPANDER_TOUCH_RST_BIT, released);
}
