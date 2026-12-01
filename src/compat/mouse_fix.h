#ifndef AVP2M_MOUSE_FIX_H
#define AVP2M_MOUSE_FIX_H
/* Mouse look by motion, not frame rate (mouse_fix.c). Call each second with avp2m_mousefix and avp2m_mousegain
   (percent): patches lithtech.exe once when on; 0 makes the patched site do the stock add again. */
int avp2m_mouse_fix(int on, int gain_pct, void (*log)(const char *));
#endif
