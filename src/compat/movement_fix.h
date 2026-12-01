#ifndef AVP2M_MOVEMENT_FIX_H
#define AVP2M_MOVEMENT_FIX_H

/* Movement amounts per 60th of a second (avp2src M-14), see movement_fix.c. Call each second with
   the cvar (avp2m_movefix): patches cshell.dll once when on and loaded; 0 makes the patched sites do
   the stock operation again. Returns 1 when it patched this call. */
int avp2m_movement_fix(int on, void (*log)(const char *));
/* Once a presented frame: the frame time for the spark chance. */
void avp2m_movement_frame(void);

#endif
