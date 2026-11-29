#include <assert.h>
#include "ota_switch.h"

int main(void) {
    assert(ota_other_slot(0) == 1);
    assert(ota_other_slot(1) == 0);
    assert(ota_other_slot(2) == -1);
    return 0;
}
