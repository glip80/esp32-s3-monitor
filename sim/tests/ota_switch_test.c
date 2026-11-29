#include <assert.h>
#include <stdint.h>
#include "ota_switch.h"

int main(void) {
    assert(ota_other_slot(0) == 1);
    assert(ota_other_slot(1) == 0);
    assert(ota_other_slot(2) == -1);
    assert(ota_other_slot(-1) == -1);
    assert(ota_other_slot(-2) == -1);

    /* Only the ESP-IDF app descriptor byte may be switched to. A blank or
       unwritten OTA slot reads 0xFF and must be rejected instead of rebooted. */
    assert(ota_is_app_image_magic(0xE9u));
    assert(!ota_is_app_image_magic(0x00u));
    assert(!ota_is_app_image_magic(0xFFu));
    assert(!ota_is_app_image_magic(0xE8u));
    assert(!ota_is_app_image_magic(0xEAu));
    return 0;
}
