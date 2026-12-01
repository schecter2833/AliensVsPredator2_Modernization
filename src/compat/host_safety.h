#ifndef AVP2M_HOST_SAFETY_H
#define AVP2M_HOST_SAFETY_H
/* Safety of a game hosted in this process (host_safety.c). Call each second with avp2m_hostsafety. */
void avp2m_host_safety(int on, void (*log)(const char *));
#endif
