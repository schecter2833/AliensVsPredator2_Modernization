#ifndef AVP2M_BROWSER_SAFETY_H
#define AVP2M_BROWSER_SAFETY_H
/* Server browser safety (browser_safety.c). Call each second with avp2m_browsersafety. */
void avp2m_browser_safety(int on, void (*log)(const char *));
#endif
