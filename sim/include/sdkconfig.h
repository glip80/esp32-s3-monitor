/*
 * Host stand-in for the generated sdkconfig.h: the symbols the UI reads.
 *
 * The strings a configured board can change (dashboard name, weather label) are
 * written into build/gen/sdkconfig_sim.h by sim/Makefile, read from the device's
 * own build/config/sdkconfig.h, so a long place name is rendered at the width the
 * panel gives it. The defaults below only cover a tree that was never configured.
 */
#pragma once

#include "sdkconfig_sim.h"

#ifndef CONFIG_MONITOR_DASHBOARD_NAME
#define CONFIG_MONITOR_DASHBOARD_NAME   "Alex's Home dashboard"
#endif

#ifndef CONFIG_MONITOR_WEATHER_LABEL
#define CONFIG_MONITOR_WEATHER_LABEL    "HERZLIYA"
#endif

#ifndef CONFIG_MONITOR_UI_SELFTEST
#define CONFIG_MONITOR_UI_SELFTEST      0
#endif
