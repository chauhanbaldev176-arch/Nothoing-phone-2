/* SPDX-License-Identifier: MIT */
/* iOS plays its vibrations as sound on a device named "Actuator". This turns that sound's level, one value per 10 ms,
 * into what the motor can do: a click at the start, a buzz once it goes on. No XNU dependency (tests/). */
#ifndef PONG_ACTUATOR_H
#define PONG_ACTUATOR_H
enum { PongActuatorFloor = 328, PongActuatorBuzzAfter = 50, PongActuatorBuzzMs = 1000 }; /* 1 % of full scale; ms; PONG_AW_MAX_MS */
enum PongActuatorDo { PongActuatorNothing, PongActuatorClick, PongActuatorBuzz, PongActuatorStop };
typedef struct { unsigned on, quiet, buzz, strength; } PongActuator;
static inline enum PongActuatorDo pong_actuator_step(PongActuator *a, unsigned peak)
{
    if (peak < PongActuatorFloor) {
        if (!a->on || (a->quiet += 10) < 20) return PongActuatorNothing;
        const unsigned buzzing = a->buzz;
        a->on = a->quiet = a->buzz = 0;
        return buzzing ? PongActuatorStop : PongActuatorNothing;
    }
    a->quiet = 0;
    a->on += 10;
    /* never below a third: a weaker drive does not move the motor */
    const unsigned level = peak > 32767 ? 255 : peak * 255 / 32767;
    if (a->on == 10) { a->strength = level < 85 ? 85 : level; return PongActuatorClick; }
    if (a->on < PongActuatorBuzzAfter || (a->buzz && (a->buzz += 10) <= PongActuatorBuzzMs)) return PongActuatorNothing;
    a->strength = level < 85 ? 85 : level;
    a->buzz = 10;
    return PongActuatorBuzz;
}
#endif
