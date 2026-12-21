#ifndef OPENATM_IDLE_SETTINGS_H
#define OPENATM_IDLE_SETTINGS_H

#define IDLE_DIM_KEY "idle-dim"
#define IDLE_BLANK_KEY "idle-blank"
#define IDLE_OFF_KEY "idle-power-off"
#define IDLE_LEVEL_KEY "idle-brightness"
#define IDLE_LED_KEY "status-led"
#define IDLE_DIM_DEFAULT 60
#define IDLE_BLANK_DEFAULT 180
#define IDLE_OFF_DEFAULT 600
#define IDLE_LEVEL_DEFAULT 15

enum { LED_AUTO, LED_OFF, LED_ON, LED_BLINK, LED_MODES };

#endif
