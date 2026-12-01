#ifndef AVP2M_TIMING_FIXES_H
#define AVP2M_TIMING_FIXES_H

/* Frame-rate fixes for the original engine, in memory (see timing_fixes.c). */
typedef void (*timing_fix_log_fn)(const char *what);

/* Which engine build the fixes recognised: 0 AVP2 1.0.9.6, 1 Primal Hunt, -1 unknown (after install). */
int avp2m_engine_build(void);
/* Install every fix whose original code is found; returns how many. Call once, on the main thread. */
int avp2m_install_timing_fixes(timing_fix_log_fn log);
/* Switch the server tick gate on or off at run time (cvar avp2m_worldtick). */
void avp2m_timing_fix_enable(int server_gate);
/* Animation milliseconds with the fraction carried (avp2m_animms), engine clock from the performance counter (avp2m_qpcclock). */
void avp2m_timing_fix_options(int anim_ms, int qpc_clock);
/* Once cshell.dll is loaded: its GetTickCount import from the performance counter (follows avp2m_qpcclock). */
int avp2m_hook_game_clock(timing_fix_log_fn log);
/* Calls of CServerMgr::Update that ran a tick, and that only serviced the network. */
void avp2m_timing_fix_stats(unsigned long *ticks, unsigned long *skipped);

#endif
