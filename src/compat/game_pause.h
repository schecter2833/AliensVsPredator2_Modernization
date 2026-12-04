#ifndef AVP2M_GAME_PAUSE_H
#define AVP2M_GAME_PAUSE_H
/* Pause the game as the Escape menu does (game_pause.c): 1 pauses (input off, and the local server's world
   stopped), 0 puts both back as they were. Returns 1 when the engine's functions were found. */
int avp2m_game_pause(int on, void (*log)(const char *));
#endif
