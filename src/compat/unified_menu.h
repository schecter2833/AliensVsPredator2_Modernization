#ifndef AVP2M_UNIFIED_MENU_H
#define AVP2M_UNIFIED_MENU_H
/* AvP2's campaigns in Primal Hunt's single-player menu (unified_menu.c). avp2m_unified_watch: once, early
   (renderer setup): hooks lithtech.exe's LoadLibraryA to patch PHCShell.dll as soon as it loads; get_on reads
   the cvar avp2m_unified. avp2m_unified_menu: each second, to follow the cvar. */
void avp2m_unified_watch(int (*get_on)(void), void (*log)(const char *));
void avp2m_unified_menu(int on, void (*log)(const char *));
#endif
