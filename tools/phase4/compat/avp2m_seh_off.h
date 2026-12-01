/* clang can't lower __try/__except for 32-bit mingw. Changed behaviour: the guarded block runs unguarded and
   the handler never runs (the engine's crash report is not written). */
#include <excpt.h>
#define __try if (1)
#define __except(x) else if (0)
#define __finally
