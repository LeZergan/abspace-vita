#include "utils/clocks.h"
#include "utils/logger.h"

#include <psp2/power.h>

void clocks_apply(void) {
    scePowerSetArmClockFrequency(333);
    scePowerSetBusClockFrequency(ABSPACE_BUS_MHZ);
    scePowerSetGpuClockFrequency(111);
    scePowerSetGpuXbarClockFrequency(111);
    l_info("clocks: ARM %d, bus %d, GPU %d, xbar %d", scePowerGetArmClockFrequency(),
           scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(),
           scePowerGetGpuXbarClockFrequency());
}
