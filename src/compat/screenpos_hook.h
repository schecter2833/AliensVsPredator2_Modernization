#ifndef AVP2M_SCREENPOS_HOOK_H
#define AVP2M_SCREENPOS_HOOK_H
#include <stdint.h>

/* Records the screen points the game's GetScreenPos (cshell.dll) returns: where target markers go. */
typedef void (*screenpos_log_fn)(const char *line);
/* Hook cshell.dll once it is loaded (cheap; call every second or so). 1 when hooked now. */
int avp2m_screenpos_install(screenpos_log_fn log);
/* The points recorded since the last call (game screen pixels), at most max. */
int avp2m_screenpos_take(int32_t (*out)[2], int max);

#endif
