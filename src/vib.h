/* Vibration hook: phase 0 diagnostics (read-only) and, later, the detour
 * that carries scePadSetVibration from the game's process to the pad. */
#ifndef PH_VIB_H
#define PH_VIB_H

/* Reads /data/anypad/vibration and schedules the first scan. Call once,
 * after log_open(). */
void vib_init(void);

/* Cheap: does nothing until the next scan is due. */
void vib_poll(long now);

#endif
