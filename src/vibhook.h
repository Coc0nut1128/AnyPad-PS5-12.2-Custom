/* The writing half of the vibration hook: install it in the game's process,
 * then poll the mailbox it writes. */
#ifndef PH_VIBHOOK_H
#define PH_VIBHOOK_H

#include <sys/types.h>

/* Points the GOT slot at a stub written at `stub`, whose records go to
 * `mailbox` (both in the process's borrowed cave page, see vib.c). Returns 1
 * if the slot now calls the stub. */
int  vibhook_install(pid_t pid, long slot, long orig, long stub, long mailbox);

/* Same, but only records the arguments and return value in the log. */
int  vibhook_install_log(pid_t pid, long slot, long orig, long stub,
                         long mailbox, const char *tag);

/* Records the whole ScePadData the game read back, so the handle it came
 * through can be tied to one of our virtual pads. `tag` is the name of the
 * function (scePadRead or scePadReadState), for the log. */
int  vibhook_install_read(pid_t pid, long slot, long orig, long stub,
                          long mailbox, const char *tag);

/* Reads every installed hook's mailbox and forwards the values to the pad. */
void vibhook_poll(long now);

/* How many processes are hooked (for the log). */
int  vibhook_count(void);

#endif
