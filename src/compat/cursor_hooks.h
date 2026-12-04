#ifndef AVP2M_CURSOR_HOOKS_H
#define AVP2M_CURSOR_HOOKS_H
#include <windows.h>

/* Hooks for the Windows cursor calls of the game modules (see cursor_hooks.c). */
#define CURSOR_MAP_RECT  0   /* data: RECT in screen coordinates, as the game passed it */
#define CURSOR_MAP_POINT 1   /* data: long[2] screen point */
#define CURSOR_UNMAP_POINT 2 /* data: long[2] screen point where the image is shown -> game-pixel screen point */
typedef void (*cursor_log_fn)(const char *line);
typedef void (*cursor_map_fn)(void *user, int kind, long *data);

void avp2m_cursor_hooks_init(cursor_log_fn log, cursor_map_fn map, void *user);
/* Patch modules not seen yet (lithtech.exe, cshell.dll). Cheap; call every second or so. */
int avp2m_hook_cursor_apis(void);
/* 1 when the game has a cursor shown (menus), 0 in gameplay. */
int avp2m_game_cursor_visible(void);
/* 1 once the game has called ShowCursor (its menus are up); before that it only recentres the cursor. */
int avp2m_game_cursor_started(void);

/* Replace one import of a module (dll name, function name); *orig gets the old address. 1 if patched. */
int avp2m_patch_import(HMODULE mod, const char *dll, const char *name, void *hook, void **orig);

/* 1: the renderer's dev panel owns the cursor; the game's SetCursorPos and ClipCursor do nothing meanwhile. */
void avp2m_cursor_set_free(int on);

#endif
