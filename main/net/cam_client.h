/*
 * Camera wall feed from the cam-dashboard service.
 *
 * Polls GET <url>/api/overview for names and online/recording state, then pulls
 * one still per online camera from GET <url>/api/frame?w=..&h=.. and decodes it
 * to RGB565 for the panel. Stills are cheaper and steadier than holding four
 * MJPEG transcodes open, and the dashboard keeps the camera credentials.
 *
 * The frame size is fixed by the UI grid: two 368x154 tiles per row fill the
 * 752x324 body. Keep them in step with ui_cameras.c.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAM_MAX_CAMERAS 6
#define CAM_NAME_LEN    40
#define CAM_ID_LEN      32
#define CAM_FRAME_W     368
#define CAM_FRAME_H     154
#define CAM_FRAME_BYTES (CAM_FRAME_W * CAM_FRAME_H * 2)

typedef struct {
    char id[CAM_ID_LEN];
    char name[CAM_NAME_LEN];
    bool online;
    bool recording;
} cam_info_t;

/** @brief Start the polling task. Needs MONITOR_CAM_URL. */
esp_err_t cam_start(void);

void cam_lock(void);
void cam_unlock(void);

/** @brief Cameras in dashboard order; valid only between lock/unlock. */
const cam_info_t *cam_infos(void);
int cam_count(void);

/**
 * @brief Latest RGB565 frame for a camera, or NULL before the first one.
 *
 * The pixel buffer is owned by the client and its contents change on the next
 * frame, so copy it while holding the lock. @p seq increments on every new
 * frame, which is the cheap test the UI uses before copying.
 */
const uint16_t *cam_frame(int index, uint32_t *seq);

/** @brief Seconds since the last successful overview poll, -1 if none. */
int cam_age_s(void);

/** @brief Number of cameras with at least one decoded frame. */
int cam_ready_count(void);

/** @brief Failed still attempts since boot. */
int cam_fail_count(void);

/** @brief Last still/decode error, for /api/metrics diagnostics (0 = none). */
int cam_last_error(void);

/** @brief True when MONITOR_CAM_URL names a dashboard (even before the first poll). */
bool cam_configured(void);

/** @brief True while the last successful overview is still fresh. */
bool cam_online(void);

#ifdef __cplusplus
}
#endif
