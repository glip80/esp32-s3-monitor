/*
 * WMO weather code to a short label, split from weather.c so the host
 * simulator can link it without the HTTP client.
 */
#include "weather.h"

const char *weather_condition_text(int code)
{
    if (code == 0) return "Clear";
    if (code == 1) return "Mainly clear";
    if (code == 2) return "Partly cloudy";
    if (code == 3) return "Overcast";
    if (code == 45 || code == 48) return "Fog";
    if (code >= 51 && code <= 57) return "Drizzle";
    if (code >= 61 && code <= 67) return "Rain";
    if (code >= 71 && code <= 77) return "Snow";
    if (code >= 80 && code <= 82) return "Showers";
    if (code == 85 || code == 86) return "Snow showers";
    if (code == 95) return "Thunderstorm";
    if (code >= 96 && code <= 99) return "Thunder + hail";
    return "Unknown";
}
