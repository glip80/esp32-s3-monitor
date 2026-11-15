/*
 * Home Assistant "active devices" feed and the service calls behind the tiles.
 *
 * Polls GET <ha_url>/api/states with a long-lived token and keeps only the
 * entities that are doing something right now: switched on, open, playing,
 * unlocked. The idle half of the house never reaches the panel.
 *
 * Taps come back as ha_call(): the UI names the entity and the service, the
 * poll task performs the POST and re-reads the states, so the tile disappears
 * or changes state within a second instead of at the next period.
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
#define HA_DOMAIN_LEN  16
#define HA_CLASS_LEN   24

/* What the entity is, not what it does: the UI picks a colour and a glyph per
   kind, and the service a tile offers. */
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
    char name[HA_NAME_LEN];          /*!< friendly name, falls back to entity_id */
    char state[HA_STATE_LEN];        /*!< HA state string ("on", "open", ...)    */
    char domain[HA_DOMAIN_LEN];      /*!< "switch", "cover", ...                 */
    char device_class[HA_CLASS_LEN]; /*!< "garage", "door", "motion", ...        */
    ha_kind_t kind;
    bool active;    /*!< doing something right now (on, open, playing, ...) */
    bool available; /*!< the entity reported a state, not unavailable/unknown */
} ha_device_t;

/** @brief Start the polling task. Needs MONITOR_HA_URL and MONITOR_HA_TOKEN. */
esp_err_t ha_start(void);

void ha_lock(void);
void ha_unlock(void);

/** @brief Active devices, newest poll first; valid only between lock/unlock. */
const ha_device_t *ha_devices(void);

/** @brief Number of entries in ha_devices() (active, idle and unavailable). */
int ha_device_count(void);

/** @brief Entries whose active flag is set, for the tab status line. */
int ha_active_count(void);

/** @brief Seconds since the last successful poll, -1 if there was none. */
int ha_age_s(void);

/** @brief True while the last successful poll is still fresh. */
bool ha_online(void);

/**
 * @brief Queue a service call on an entity.
 *
 * Posts {"entity_id": ...} to <url>/api/services/<domain>/<service>, then
 * re-reads the states. The domain is taken from the entity id, so the caller
 * passes only the service ("turn_off", "open_cover", "media_pause", ...).
 *
 * Non-blocking: the call is performed by the poll task. Returns
 * ESP_ERR_INVALID_STATE when the feed is not running and ESP_ERR_NO_MEM when
 * the queue is full.
 */
esp_err_t ha_call(const char *entity_id, const char *service);

#ifdef __cplusplus
}
#endif
