/* The writing half of the vibration hook: install it in the game's process,
 * then poll the mailbox it writes. */
#ifndef PH_VIBHOOK_H
#define PH_VIBHOOK_H

#include <sys/types.h>

/* Points the GOT slot at a stub written into cave_page. Returns 1 if the
 * slot now calls the stub. */
int  vibhook_install(pid_t pid, long slot, long orig, long cave_page);

/* Same, but only records the arguments and return value in the log. */
int  vibhook_install_log(pid_t pid, long slot, long orig, long cave_page,
                         const char *tag);

/* Records the pad data pointer's timestamp so the virtual pad's handle can
 * be identified. */
int  vibhook_install_read(pid_t pid, long slot, long orig, long cave_page);

/* Reads every installed hook's mailbox and forwards the values to the pad. */
void vibhook_poll(long now);

/* How many processes are hooked (for the log). */
int  vibhook_count(void);

#endif
