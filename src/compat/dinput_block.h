#ifndef AVP2M_DINPUT_BLOCK_H
#define AVP2M_DINPUT_BLOCK_H
/* Holds the game's DirectInput mouse still (no motion, no buttons) while avp2m_dinput_block(1) is in force:
   the renderer's dev panel uses the Windows cursor meanwhile. Installs itself on first use; 1 if installed. */
int avp2m_dinput_block(int on, void (*log)(const char *));
#endif
