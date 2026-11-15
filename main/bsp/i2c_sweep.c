#include "sdkconfig.h"

#if CONFIG_MONITOR_I2C_SWEEP

#include "i2c_sweep.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"

static const char *TAG = "i2c_sweep";

#define HALF_BIT_US 5

/* Pins worth trying: everything loose on this board except the ones that would
   break execution if driven — flash/PSRAM (26-37), USB (19/20), the console
   UART (43/44), and the strapping pins (0/3/45/46). */
static const int s_candidates[] = {4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17, 18, 21, 38, 47, 48};
#define N_CANDIDATES (sizeof(s_candidates) / sizeof(s_candidates[0]))

static int s_sda;
static int s_scl;

static inline void delay_half(void)
{
    esp_rom_delay_us(HALF_BIT_US);
}

static inline void sda_set(int level)
{
    gpio_set_level(s_sda, level);
}

static inline void scl_set(int level)
{
    gpio_set_level(s_scl, level);
}

static inline int sda_read(void)
{
    return gpio_get_level(s_sda);
}

static bool bus_setup(int sda, int scl)
{
    s_sda = sda;
    s_scl = scl;
    for (int i = 0; i < 2; i++) {
        const int pin = i ? scl : sda;
        gpio_reset_pin(pin);
        gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT_OD);
        gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
        gpio_set_level(pin, 1);
    }
    delay_half();

    /* Both lines must float high with the outputs released. A pin that reads low
       is held down by something (a peripheral driving it, or a strap), so it can
       never be part of an idle I2C bus — and probing it would "ACK" every byte. */
    if (sda_read() == 0) {
        return false;
    }
    return true;
}

static void bus_release(void)
{
    gpio_reset_pin(s_sda);
    gpio_reset_pin(s_scl);
}

static void bb_start(void)
{
    sda_set(1);
    scl_set(1);
    delay_half();
    sda_set(0);
    delay_half();
    scl_set(0);
    delay_half();
}

static void bb_stop(void)
{
    sda_set(0);
    delay_half();
    scl_set(1);
    delay_half();
    sda_set(1);
    delay_half();
}

/* Returns true when the slave pulls SDA low on the ninth clock (ACK). */
static bool bb_write_byte(uint8_t byte)
{
    for (int bit = 7; bit >= 0; bit--) {
        sda_set((byte >> bit) & 1);
        delay_half();
        scl_set(1);
        delay_half();
        scl_set(0);
        delay_half();
    }
    sda_set(1); /* release for the acknowledge bit */
    delay_half();
    scl_set(1);
    delay_half();
    const bool ack = (sda_read() == 0);
    scl_set(0);
    delay_half();
    return ack;
}

static bool probe_addr(uint8_t addr7)
{
    bb_start();
    const bool ack = bb_write_byte((uint8_t)(addr7 << 1));
    bb_stop();
    return ack;
}

int i2c_sweep_run(const uint8_t *addrs, int n_addrs)
{
    int hits = 0;
    ESP_LOGW(TAG, "sweeping %u candidate pins for %d address(es)", (unsigned)N_CANDIDATES, n_addrs);

    for (size_t i = 0; i < N_CANDIDATES; i++) {
        for (size_t j = 0; j < N_CANDIDATES; j++) {
            if (i == j) {
                continue;
            }
            if (!bus_setup(s_candidates[i], s_candidates[j])) {
                bus_release();
                continue;
            }
            for (int k = 0; k < n_addrs; k++) {
                if (probe_addr(addrs[k])) {
                    ESP_LOGW(TAG, "  ACK 0x%02X with SDA=GPIO%d SCL=GPIO%d",
                             addrs[k], s_candidates[i], s_candidates[j]);
                    hits++;
                }
            }
            bus_release();
        }
    }

    if (hits == 0) {
        ESP_LOGE(TAG, "no device answered on any candidate pair: the bus is not on an exposed pin");
    }
    return hits;
}

#endif /* CONFIG_MONITOR_I2C_SWEEP */
