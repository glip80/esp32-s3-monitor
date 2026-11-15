/*
 * Home Assistant "active devices" feed.
 *
 * Polls GET <ha_url>/api/states with a long-lived token and keeps only the
 * entities that are doing something right now: switched on, open, playing,
 * unlocked. The idle half of the house never reaches the panel.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HA_MAX_DEVICES 32
#define HA_NAME_LEN    40
#define HA_ID_LEN      64
#define HA_STATE_LEN   20

/* What the entity is, not what it does: the UI picks a colour per kind. */
typedef enum {
    HA_KIND_NONE = 0, /*!< not an active device worth listing   */
    HA_KIND_LOAD,     /*!< switch, light, fan, siren            */
    HA_KIND_COVER,    /*!< curtain, garage door                 */
    HA_KIND_MEDIA,    /*!< cast player                          */
    HA_KIND_CLIMATE,  /*!< boiler, thermostat, water heater     */
    HA_KIND_SENSOR,   /*!< door/window/motion reading "on"      */
    HA_KIND_LOCK,
    HA_KIND_VACUUM,
} ha_kind_t;

typedef struct {
    char entity_id[HA_ID_LEN];
    char name[HA_NAME_LEN];   /*!< friendly name, falls back to entity_id */
    char state[HA_STATE_LEN]; /*!< HA state string ("on", "open", ...)    */
    ha_kind_t kind;
} ha_device_t;

/** @brief Start the polling task. Needs MONITOR_HA_URL and MONITOR_HA_TOKEN. */
esp_err_t ha_start(void);

void ha_lock(void);
void ha_unlock(void);

/** @brief Active devices, newest poll first; valid only between lock/unlock. */
const ha_device_t *ha_devices(void);

/** @brief Number of entries in ha_devices(). */
int ha_device_count(void);

/** @brief Seconds since the last successful poll, -1 if there was none. */
int ha_age_s(void);

/** @brief True while the last successful poll is still fresh. */
bool ha_online(void);

#ifdef __cplusplus
}
#endif
