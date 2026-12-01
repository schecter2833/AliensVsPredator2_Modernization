/* mingw-w64's tchar.h, with _MBCS in C++, declares _tcsinc/_tcscmp/_tcsicmp as CRT imports that no CRT exports
   (VC6's mapped them to the _mbs functions). stringmgr.cpp calls them; these are the import slots it reads,
   pointing at the _mbs functions. */
#include <mbstring.h>
static unsigned char *__cdecl tcsinc(const unsigned char *p) { return _mbsinc(p); }
static int __cdecl tcscmp(const unsigned char *a, const unsigned char *b) { return _mbscmp(a, b); }
static int __cdecl tcsicmp(const unsigned char *a, const unsigned char *b) { return _mbsicmp(a, b); }
void *_imp___tcsinc = (void *)tcsinc;
void *_imp___tcscmp = (void *)tcscmp;
void *_imp___tcsicmp = (void *)tcsicmp;
