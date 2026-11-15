#include "ui_visual.h"

lv_obj_t *ui_visual_create(lv_obj_t *parent, int x, int y, int w, int h)
{
    return ui_orb_create(parent, x, y, w, h);
}

void ui_visual_set_emotion(ai_emotion_t e)
{
    ui_orb_set_emotion(e);
}

void ui_visual_set_state(ai_state_t s)
{
    ui_orb_set_state(s);
}

void ui_visual_set_active(bool on)
{
    ui_orb_set_active(on);
}

void ui_visual_set_level(float level)
{
    ui_orb_set_level(level);
}
