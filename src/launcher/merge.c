/*
 * merge.c - builds the avp2m_merge folder for the unified game (AVP2's campaigns in Primal Hunt's menu)
 * from the player's own AVP2 and Primal Hunt installs.  Nothing of either game ships with the project:
 * the two files written here are made from the .rez archives on the player's disk.
 *
 *   Attributes\Missions.txt  Primal Hunt's mission sets, then every AVP2 mission set renumbered to
 *                            follow them (AVP2 MissionK becomes Mission<PH count + K>), then Primal
 *                            Hunt's Campaign sections.  Primal Hunt's sets keep their numbers, so its
 *                            own campaigns and saves are unchanged.
 *   Attributes\FX.txt        Primal Hunt's effects, with the menu model Primal Hunt leaves unused
 *                            (its "Sp_Drone" entry: the predalien, under AlienFX "Sp_Predalien") given
 *                            AVP2's drone, named "Sp_AVP2Drone" for the AVP2 Alien link.  The slot is
 *                            reused rather than a new entry added, because Primal Hunt does not find
 *                            ScaleFX entries past the end of its own list.
 *
 * Copyright (C) 2026 AVP2 Modernization contributors.  GPL-3.0, see LICENSE.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "merge.h"

/* ---- reading a file out of a LithTech .rez archive ---- */

#define REZ_HEADER 127   /* two 60-byte strings with their line ends, and an end-of-file mark */

typedef struct { const char *want; unsigned pos, size; int found; } RezFind;

static int rez_walk(FILE *f, unsigned pos, unsigned size, const char *path, RezFind *rf, int depth)
{
    unsigned char *d;
    unsigned i = 0;
    if (depth > 16 || size > 8u * 1024 * 1024) return 0;
    d = (unsigned char *)malloc(size + 1);
    if (!d) return 0;
    if (fseek(f, (long)pos, SEEK_SET) || fread(d, 1, size, f) != size) { free(d); return 0; }
    d[size] = 0;
    while (i + 4 <= size) {
        unsigned type = *(unsigned *)(d + i);
        i += 4;
        if (type == 1) {                         /* a folder: pos, size, time, name */
            unsigned p, s;
            char sub[512];
            const char *name;
            if (i + 12 > size) break;
            p = *(unsigned *)(d + i); s = *(unsigned *)(d + i + 4);
            i += 12;
            name = (const char *)d + i;
            i += (unsigned)strlen(name) + 1;
            _snprintf(sub, sizeof sub, "%s%s/", path, name); sub[sizeof sub - 1] = 0;
            if (!_strnicmp(sub, rf->want, strlen(sub)))   /* only folders on the way */
                rez_walk(f, p, s, sub, rf, depth + 1);
        } else {                                 /* a file: pos, size, time, id, type, key count, name, text, keys */
            unsigned p, s, nk;
            char ext[5], full[512];
            const char *name;
            if (i + 24 > size) break;
            p = *(unsigned *)(d + i); s = *(unsigned *)(d + i + 4);
            ext[0] = (char)d[i + 19]; ext[1] = (char)d[i + 18]; ext[2] = (char)d[i + 17]; ext[3] = (char)d[i + 16]; ext[4] = 0;
            nk = *(unsigned *)(d + i + 20);
            i += 24;
            name = (const char *)d + i;
            i += (unsigned)strlen(name) + 1;
            i += (unsigned)strlen((const char *)d + i) + 1;
            i += 4 * nk;
            {
                char x[5];
                int a = 0, b = 4, k;
                while (a < 4 && (ext[a] == 0 || ext[a] == ' ')) a++;           /* stored reversed, padded */
                while (b > a && (ext[b - 1] == 0 || ext[b - 1] == ' ')) b--;
                for (k = a; k < b; k++) x[k - a] = ext[k];
                x[b - a] = 0;
                _snprintf(full, sizeof full, "%s%s%s%s", path, name, x[0] ? "." : "", x); full[sizeof full - 1] = 0;
            }
            if (!_stricmp(full, rf->want)) { rf->pos = p; rf->size = s; rf->found = 1; }
        }
    }
    free(d);
    return rf->found;
}

/* The file's text from the archive, or NULL. */
static char *rez_read(const char *rez, const char *want, unsigned *len)
{
    FILE *f = fopen(rez, "rb");
    unsigned hdr[3];
    RezFind rf;
    char *out = NULL;
    if (!f) return NULL;
    memset(&rf, 0, sizeof rf);
    rf.want = want;
    if (!fseek(f, REZ_HEADER, SEEK_SET) && fread(hdr, 4, 3, f) == 3 && rez_walk(f, hdr[1], hdr[2], "", &rf, 0)
        && rf.size < 16u * 1024 * 1024 && (out = (char *)malloc(rf.size + 1)) != NULL) {
        if (fseek(f, (long)rf.pos, SEEK_SET) || fread(out, 1, rf.size, f) != rf.size) { free(out); out = NULL; }
        else { out[rf.size] = 0; *len = rf.size; }
    }
    fclose(f);
    return out;
}

/* The copy the game would use: from the last archive in load order that has it. */
static char *rez_read_last(const char *dir, const char *const *rezzes, const char *want, unsigned *len, char *from, size_t fromlen)
{
    char *best = NULL;
    int i;
    for (i = 0; rezzes[i]; i++) {
        char p[MAX_PATH * 2];
        unsigned l = 0;
        char *t;
        _snprintf(p, sizeof p, "%s\\%s", dir, rezzes[i]); p[sizeof p - 1] = 0;
        t = rez_read(p, want, &l);
        if (t) { free(best); best = t; *len = l; if (from) { _snprintf(from, fromlen, "%s", p); from[fromlen - 1] = 0; } }
    }
    return best;
}

/* ---- text helpers ---- */

typedef struct { char *p; size_t n, cap; } Buf;

static void put(Buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t c = (b->cap ? b->cap * 2 : 65536);
        while (c < b->n + n + 1) c *= 2;
        b->p = (char *)realloc(b->p, c);
        b->cap = c;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }

/* Next section header ("[" at the start of a line) at or after s, or end. */
static const char *next_section(const char *s, const char *end)
{
    const char *p = s;
    while (p < end) {
        if (*p == '[' && (p == s || p[-1] == '\n')) return p;
        p = memchr(p, '\n', (size_t)(end - p));
        if (!p) return end;
        p++;
    }
    return end;
}

static const char *line_end(const char *s, const char *end)
{
    const char *p = memchr(s, '\n', (size_t)(end - s));
    return p ? p + 1 : end;
}

static int mission_number(const char *sec)   /* "[MissionN]" -> N, else -1 */
{
    int n;
    char c;
    if (_strnicmp(sec, "[Mission", 8)) return -1;
    if (sscanf(sec + 8, "%d%c", &n, &c) == 2 && c == ']') return n;
    return -1;
}

/* Does the section [s, e) have  Name = "<name>" ? */
static int section_named(const char *s, const char *e, const char *name)
{
    const char *p = s;
    size_t nl = strlen(name);
    while (p < e) {
        const char *le = line_end(p, e);
        if (!_strnicmp(p, "Name", 4) && (p[4] == ' ' || p[4] == '\t' || p[4] == '=')) {
            const char *q = memchr(p, '"', (size_t)(le - p));
            if (q && (size_t)(le - q) > nl + 1 && !_strnicmp(q + 1, name, nl) && q[1 + nl] == '"') return 1;
        }
        p = le;
    }
    return 0;
}

static int write_file(const char *path, const Buf *b)
{
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return 0;
    ok = fwrite(b->p, 1, b->n, f) == b->n;
    return fclose(f) == 0 && ok;
}

/* ---- the merge ---- */

static int merge_missions(const char *ph, unsigned phn, const char *av, unsigned avn, Buf *out, char *err, size_t errlen)
{
    const char *pe = ph + phn, *ae = av + avn, *s, *camp = NULL;
    int phcount = -1, added = 0;
    char line[160];
    /* Primal Hunt's mission sets: everything before its first Campaign section. */
    for (s = next_section(ph, pe); s < pe; s = next_section(line_end(s, pe), pe)) {
        int n = mission_number(s);
        if (n > phcount) phcount = n;
        if (!camp && !_strnicmp(s, "[Campaign", 9)) camp = s;
    }
    if (phcount < 0 || !camp) { _snprintf(err, errlen, "Primal Hunt's Missions.txt does not look as expected."); return 0; }
    phcount++;
    put(out, ph, (size_t)(camp - ph));
    _snprintf(line, sizeof line, "\r\n/*\r\n\tAVP2's missions, from Mission%d on (added by the AVP2 Modernization launcher)\r\n*/\r\n\r\n", phcount);
    puts_(out, line);
    /* Every AVP2 mission set, renumbered after Primal Hunt's. */
    for (s = next_section(av, ae); s < ae;) {
        const char *e = next_section(line_end(s, ae), ae);
        int n = mission_number(s);
        if (n >= 0) {
            const char *body = line_end(s, ae), *be = e;
            /* the body runs up to the next section; leave out a trailing comment block that heads the next one */
            _snprintf(line, sizeof line, "[Mission%d]\r\n// AVP2 Mission%d\r\n", phcount + n, n);
            puts_(out, line);
            put(out, body, (size_t)(be - body));
            added++;
        }
        s = e;
    }
    if (!added) { _snprintf(err, errlen, "AVP2's Missions.txt has no mission sets."); return 0; }
    puts_(out, "\r\n");
    put(out, camp, (size_t)(pe - camp));
    return 1;
}

static int merge_fx(const char *ph, unsigned phn, const char *av, unsigned avn, Buf *out, char *err, size_t errlen)
{
    const char *pe = ph + phn, *ae = av + avn, *s, *e;
    const char *ps = NULL, *pse = NULL, *as = NULL, *ase = NULL;
    for (s = next_section(ph, pe); s < pe; s = e) {
        e = next_section(line_end(s, pe), pe);
        if (!_strnicmp(s, "[ScaleFX", 8) && section_named(s, e, "Sp_Drone")) { ps = s; pse = e; break; }
    }
    for (s = next_section(av, ae); s < ae; s = e) {
        e = next_section(line_end(s, ae), ae);
        if (!_strnicmp(s, "[ScaleFX", 8) && section_named(s, e, "Sp_Drone")) { as = s; ase = e; break; }
    }
    if (!ps || !as) { _snprintf(err, errlen, "The menu model Sp_Drone was not found in %s FX.txt.", ps ? "AVP2's" : "Primal Hunt's"); return 0; }
    put(out, ph, (size_t)(line_end(ps, pe) - ph));          /* up to and with Primal Hunt's [ScaleFXn] line */
    puts_(out, "// AVP2's drone for the unified single-player menu (added by the AVP2 Modernization launcher)\r\n");
    {
        const char *p = line_end(as, ae);                    /* AVP2's entry, renamed */
        while (p < ase) {
            const char *le = line_end(p, ase);
            if (!_strnicmp(p, "Name", 4) && section_named(p, le, "Sp_Drone")) puts_(out, "Name              = \"Sp_AVP2Drone\"\r\n");
            else put(out, p, (size_t)(le - p));
            p = le;
        }
    }
    put(out, pse, (size_t)(pe - pse));
    return 1;
}

int avp2m_build_merge(const char *outdir, const char *avp2dir, const char *phdir, char *err, size_t errlen)
{
    static const char *const avp2_rez[] = { "AVP2.REZ", "AVP2L.REZ", "AVP2DLL.REZ", "AVP2P.REZ", "AVP2P1.REZ", "AVP2SP.REZ", "AVP2P5.REZ", NULL };
    static const char *const ph_rez[] = { "multi.rez", "AVP2dll.rez", "AVP2l.rez", "dialogue.rez", "avp2p.rez", "avp2p1.rez", "avp2x.rez", NULL };
    char *am, *pm, *af, *pf, path[MAX_PATH * 2];
    unsigned amn = 0, pmn = 0, afn = 0, pfn = 0;
    Buf mo = { 0 }, fo = { 0 };
    int ok = 0;
    err[0] = 0;
    am = rez_read_last(avp2dir, avp2_rez, "Attributes/Missions.txt", &amn, NULL, 0);
    pm = rez_read_last(phdir, ph_rez, "Attributes/Missions.txt", &pmn, NULL, 0);
    af = rez_read_last(avp2dir, avp2_rez, "Attributes/FX.txt", &afn, NULL, 0);
    pf = rez_read_last(phdir, ph_rez, "Attributes/FX.txt", &pfn, NULL, 0);
    if (!am || !af) _snprintf(err, errlen, "AVP2's Missions.txt or FX.txt was not found in the .rez files of %s.", avp2dir);
    else if (!pm || !pf) _snprintf(err, errlen, "Primal Hunt's Missions.txt or FX.txt was not found in the .rez files of %s.", phdir);
    else if (merge_missions(pm, pmn, am, amn, &mo, err, errlen) && merge_fx(pf, pfn, af, afn, &fo, err, errlen)) {
        CreateDirectoryA(outdir, NULL);
        _snprintf(path, sizeof path, "%s\\Attributes", outdir); path[sizeof path - 1] = 0;
        CreateDirectoryA(path, NULL);
        _snprintf(path, sizeof path, "%s\\Attributes\\Missions.txt", outdir); path[sizeof path - 1] = 0;
        ok = write_file(path, &mo);
        _snprintf(path, sizeof path, "%s\\Attributes\\FX.txt", outdir); path[sizeof path - 1] = 0;
        ok = ok && write_file(path, &fo);
        if (!ok) _snprintf(err, errlen, "Could not write the avp2m_merge folder (%s).", outdir);
    }
    err[errlen - 1] = 0;
    free(am); free(pm); free(af); free(pf); free(mo.p); free(fo.p);
    return ok;
}
