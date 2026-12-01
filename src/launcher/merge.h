/* merge.h - builds avp2m_merge (the unified game's mission list and menu models) from the player's installs.
 * Copyright (C) 2026 AVP2 Modernization contributors.  GPL-3.0, see LICENSE. */
#ifndef AVP2M_LAUNCHER_MERGE_H
#define AVP2M_LAUNCHER_MERGE_H
#include <stddef.h>

/* Writes <outdir>\Attributes\Missions.txt and FX.txt.  Returns 1, or 0 with a message in err. */
int avp2m_build_merge(const char *outdir, const char *avp2dir, const char *phdir, char *err, size_t errlen);

#endif
