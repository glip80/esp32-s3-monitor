/*
 * OTA slot selection shared by the console's `switch` command and the host
 * test. Slots are the numeric suffix of the `ota_0`/`ota_1` app partitions.
 * @return the other slot (0 <-> 1), or -1 when the input is not an OTA slot.
 */
#ifndef OTA_SWITCH_H
#define OTA_SWITCH_H

#include <stdbool.h>
#include <stdint.h>

int ota_other_slot(int running_slot);

/* ESP-IDF application images start with the 0xE9 app descriptor byte. A blank
 * or unwritten OTA slot reads 0xFF, so a switch target must be proven to hold
 * an app image before it is made bootable. */
bool ota_is_app_image_magic(uint8_t first_byte);

#endif /* OTA_SWITCH_H */
