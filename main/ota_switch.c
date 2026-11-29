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
