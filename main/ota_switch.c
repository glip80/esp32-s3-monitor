#include "ota_switch.h"

int ota_other_slot(int running_slot)
{
    if (running_slot == 0) {
        return 1;
    }
    if (running_slot == 1) {
        return 0;
    }
    return -1;
}

bool ota_is_app_image_magic(uint8_t first_byte)
{
    return first_byte == 0xE9u;
}
