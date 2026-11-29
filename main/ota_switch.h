/*
 * OTA slot selection shared by the console's `switch` command and the host
 * test. Slots are the numeric suffix of the `ota_0`/`ota_1` app partitions.
 * @return the other slot (0 <-> 1), or -1 when the input is not an OTA slot.
 */
#ifndef OTA_SWITCH_H
#define OTA_SWITCH_H

int ota_other_slot(int running_slot);

#endif /* OTA_SWITCH_H */
