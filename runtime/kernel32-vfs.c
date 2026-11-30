/* Layered Data lookup ("mod VFS") as implemented in runtime/kernel32.c.
 *
 * This is an excerpt, not a standalone translation unit. It is copied
 * verbatim from the port's kernel32 shim so the hook points can be reviewed
 * on their own. The helpers it calls live in the surrounding runtime:
 *
 *   g_game_dir        char[1024], host path of the game folder (\skyrim\ maps here)
 *   rt_host_path()    Windows path -> host path, no mod layering
 *   resolve_ci()      case-insensitive path fixup on Android storage
 *   attrs_of()        struct stat -> Win32 attributes
 *   find_fill(), find_next(), GFind, H_FIND, h_new(), h_get(), h_slot()
 *   GSTR(), ARG(), RET(), M32(), MEM, LOG(), TRACE(), SHIM()
 *
 * Sections appear in the order below:
 *   1. GFind, the find handle used by the merged listing
 *   2. the VFS core (host_data_rel, cache, find, merge)
 *   3. the four call sites that use it
 *   4. the find_next loop that walks a merged listing
 *   5. attrs_of, used by the two attribute hooks
 */

/* ---------------------------------------------------------------- 1. GFind */

typedef struct { DIR *d; char dir[1024]; char pat[260]; struct MEnt_ *ents; int nent, ient; } GFind;

/* ------------------------------------------------------------ 2. VFS core */

/* ===================== layered Data lookup (mods) ===================== */
/* Reads of <game>/Data/... resolve across the mod roots listed in
   <game>/port/mods.txt before the real Data folder, and Data directory
   listings are merged, so a mod's files are used without being copied into
   Data. Writes, and every path outside Data, keep the old behaviour. With no
   manifest (modvfs_init finds nothing) all of this is a no-op. */

/* Copies the Data-relative remainder of `host` into `rel`; returns 0 when the
   path is not under Data. The game opens assets with relative paths such as
   `Data\Textures\...`, so accept those as well as an absolute path inside
   <game>/Data. */
static int host_data_rel(const char *host, char *rel, size_t relsz) {
    size_t gl = strlen(g_game_dir);
    if (gl && g_game_dir[gl - 1] == '/') gl--;
    const char *p;
    if (gl && !strncasecmp(host, g_game_dir, gl) && host[gl] == '/') {
        p = host + gl + 1;
    } else if (host[0] == '/') {
        return 0; /* absolute path outside the game folder */
    } else {
        p = host;
        while (p[0] == '.' && p[1] == '/') p += 2;
    }
    if (strncasecmp(p, "Data", 4)) return 0;
    if (p[4] == 0) { rel[0] = 0; return 1; }
    if (p[4] != '/') return 0;
    snprintf(rel, relsz, "%s", p + 5);
    return 1;
}

/* data_rel (lowercased) -> winning host path, or a cached miss. Keys repeat
   across opens (sounds, scripts), so this keeps a modded install from
   stat-ing every root again for every open.

   Open addressing with a bounded probe and eviction. A fixed table without
   eviction filled after a few thousand distinct paths and then made every
   later lookup walk and case-compare the whole table, which dominated startup
   with a large mod list. */
#define MODCACHE_SLOTS (1 << 17)
#define MODCACHE_MAXPROBE 24
static struct { char *key; char *val; int hit; } g_modcache[MODCACHE_SLOTS];
static int g_modcache_rev = -1;
static pthread_mutex_t g_modcache_mu = PTHREAD_MUTEX_INITIALIZER;

static unsigned modcache_hash(const char *s) {
    unsigned h = 2166136261u;
    for (; *s; s++) h = (h ^ (unsigned char)tolower((unsigned char)*s)) * 16777619u;
    return h;
}
static void modcache_reset_locked(void) {
    for (int i = 0; i < MODCACHE_SLOTS; i++) {
        free(g_modcache[i].key);
        free(g_modcache[i].val);
        g_modcache[i].key = NULL;
        g_modcache[i].val = NULL;
        g_modcache[i].hit = 0;
    }
}

/* Per-(root, directory) memo: the case-corrected host path of a mod root's
   Data-relative directory ("" is the root itself), or a miss when that root
   has no such directory. Resolving a deep path component by component for
   every root on every lookup is expensive; most roots lack most directories,
   so this answers each (root, directory) once per manifest revision. */
#define DIRMEMO_SLOTS (1 << 15)
#define DIRMEMO_MAXPROBE 16
static struct { char *key; char *host; } g_dirmemo[DIRMEMO_SLOTS];
static int g_dirmemo_rev = -1;
static pthread_mutex_t g_dirmemo_mu = PTHREAD_MUTEX_INITIALIZER;

static void dirmemo_reset_locked(void) {
    for (int i = 0; i < DIRMEMO_SLOTS; i++) {
        free(g_dirmemo[i].key);
        free(g_dirmemo[i].host);
        g_dirmemo[i].key = NULL;
        g_dirmemo[i].host = NULL;
    }
}

/* Copies the host path of root `ri`'s directory `dir_rel` into `out` and
   returns 1, or returns 0 when the root has no such directory. */
static int root_dir_host(int ri, const char *dir_rel, char *out, size_t outsz) {
    const char *root = modvfs_root(ri);
    if (!root || !*root) return 0;
    if (!dir_rel[0]) { snprintf(out, outsz, "%s", root); return 1; }

    char key[1024];
    if (snprintf(key, sizeof key, "%d|%s", ri, dir_rel) >= (int)sizeof key) return 0;
    unsigned h = modcache_hash(key);
    pthread_mutex_lock(&g_dirmemo_mu);
    if (g_dirmemo_rev != modvfs_revision()) { dirmemo_reset_locked(); g_dirmemo_rev = modvfs_revision(); }
    for (int p = 0; p <= DIRMEMO_MAXPROBE; p++) {
        int i = (int)((h + (unsigned)p) & (DIRMEMO_SLOTS - 1));
        if (!g_dirmemo[i].key) break;
        if (!strcmp(g_dirmemo[i].key, key)) {
            if (!g_dirmemo[i].host) { pthread_mutex_unlock(&g_dirmemo_mu); return 0; }
            snprintf(out, outsz, "%s", g_dirmemo[i].host);
            pthread_mutex_unlock(&g_dirmemo_mu);
            return 1;
        }
    }
    pthread_mutex_unlock(&g_dirmemo_mu);

    char cand[1024];
    char *host = NULL;
    if (snprintf(cand, sizeof cand, "%s/%s", root, dir_rel) < (int)sizeof cand && resolve_ci(cand))
        host = strdup(cand);

    pthread_mutex_lock(&g_dirmemo_mu);
    if (g_dirmemo_rev != modvfs_revision()) { dirmemo_reset_locked(); g_dirmemo_rev = modvfs_revision(); }
    int slot = -1;
    for (int p = 0; p <= DIRMEMO_MAXPROBE; p++) {
        int i = (int)((h + (unsigned)p) & (DIRMEMO_SLOTS - 1));
        if (!g_dirmemo[i].key || !strcmp(g_dirmemo[i].key, key)) { slot = i; break; }
    }
    if (slot < 0) {
        slot = (int)((h + DIRMEMO_MAXPROBE) & (DIRMEMO_SLOTS - 1));
        free(g_dirmemo[slot].key);
        free(g_dirmemo[slot].host);
        g_dirmemo[slot].key = NULL;
        g_dirmemo[slot].host = NULL;
    }
    int ok;
    if (g_dirmemo[slot].key) {  /* another thread got there first */
        free(host);
        ok = g_dirmemo[slot].host != NULL;
        if (ok) snprintf(out, outsz, "%s", g_dirmemo[slot].host);
    } else {
        g_dirmemo[slot].key = strdup(key);
        g_dirmemo[slot].host = host;
        ok = host != NULL;
        if (ok) snprintf(out, outsz, "%s", host);
    }
    pthread_mutex_unlock(&g_dirmemo_mu);
    return ok;
}

/* Highest-priority mod root that provides `data_rel`; 1 and the host path in
   `out` when found, else 0 (the caller then uses the real Data path). */
static int modvfs_find_data(const char *data_rel, char *out, size_t outsz) {
    if (!data_rel[0]) return 0;
    unsigned h = modcache_hash(data_rel);
    pthread_mutex_lock(&g_modcache_mu);
    if (g_modcache_rev != modvfs_revision()) { modcache_reset_locked(); g_modcache_rev = modvfs_revision(); }
    int state = -1;
    for (int p = 0; p <= MODCACHE_MAXPROBE; p++) {
        int i = (int)((h + (unsigned)p) & (MODCACHE_SLOTS - 1));
        if (!g_modcache[i].key) break;
        if (!strcasecmp(g_modcache[i].key, data_rel)) {
            state = g_modcache[i].hit;
            if (state && g_modcache[i].val) snprintf(out, outsz, "%s", g_modcache[i].val);
            break;
        }
    }
    pthread_mutex_unlock(&g_modcache_mu);
    if (state >= 0) return state;

    /* Split into the parent directory and the file name so each root is tested
       for the directory once and reused across every file it holds. */
    char paren[1024], base[512];
    const char *sl = strrchr(data_rel, '/');
    if (sl) {
        size_t pl = (size_t)(sl - data_rel);
        if (pl >= sizeof paren) pl = sizeof paren - 1;
        memcpy(paren, data_rel, pl);
        paren[pl] = 0;
        snprintf(base, sizeof base, "%s", sl + 1);
    } else {
        paren[0] = 0;
        snprintf(base, sizeof base, "%s", data_rel);
    }

    char winner[1024];
    int hit = 0, nroots = modvfs_root_count();
    for (int i = 0; i < nroots && !hit; i++) {
        char hd[1024];
        if (!root_dir_host(i, paren, hd, sizeof hd)) continue;
        char cand[1400];
        if (snprintf(cand, sizeof cand, "%s/%s", hd, base) >= (int)sizeof cand) continue;
        if (resolve_ci(cand)) { snprintf(winner, sizeof winner, "%s", cand); hit = 1; }
    }

    pthread_mutex_lock(&g_modcache_mu);
    if (g_modcache_rev != modvfs_revision()) { modcache_reset_locked(); g_modcache_rev = modvfs_revision(); }
    int slot = -1;
    for (int p = 0; p <= MODCACHE_MAXPROBE; p++) {
        int i = (int)((h + (unsigned)p) & (MODCACHE_SLOTS - 1));
        if (!g_modcache[i].key || !strcasecmp(g_modcache[i].key, data_rel)) { slot = i; break; }
    }
    if (slot < 0) {
        slot = (int)((h + MODCACHE_MAXPROBE) & (MODCACHE_SLOTS - 1));
        free(g_modcache[slot].key);
        free(g_modcache[slot].val);
        g_modcache[slot].key = NULL;
        g_modcache[slot].val = NULL;
    }
    char *ck = strdup(data_rel);
    if (ck) {
        free(g_modcache[slot].key);
        g_modcache[slot].key = ck;
        g_modcache[slot].hit = hit;
        free(g_modcache[slot].val);
        g_modcache[slot].val = hit ? strdup(winner) : NULL;
    }
    pthread_mutex_unlock(&g_modcache_mu);
    if (hit) snprintf(out, outsz, "%s", winner);
    return hit;
}

/* One entry of a merged Data directory listing. pri is the layer index
   (0 = highest priority mod root), used to pick the winner on a name clash. */
typedef struct MEnt_ { char name[260]; uint32_t attrs; uint64_t size; time_t mtime; int pri; } MEnt;

static int ment_cmp(const void *a, const void *b) {
    const MEnt *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    return c ? c : x->pri - y->pri;
}

/* Merges the Data subdirectory `data_rel` across the mod roots (highest
   priority first) and the real Data folder (last). Returns a malloc'd array
   and its count, or NULL when nothing matched (the caller then falls back to
   a plain opendir of the base directory). */
static MEnt *modvfs_merge_dir(const char *data_rel, int *count) {
    int nroots = modvfs_root_count();
    int cap = 256, n = 0;
    MEnt *v = malloc(sizeof(MEnt) * (size_t)cap);
    if (!v) return NULL;
    for (int li = 0; li <= nroots; li++) {
        char dir[1024];
        if (li < nroots) {
            /* A root that has no such directory is skipped without walking and
               case-fixing its whole path (memoised per root and directory). */
            if (!root_dir_host(li, data_rel, dir, sizeof dir)) continue;
        } else {
            snprintf(dir, sizeof dir, "%s/Data/%s", g_game_dir, data_rel);
            resolve_ci(dir);
        }
        DIR *d = opendir(dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char full[1400];
            struct stat st;
            snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
            if (stat(full, &st)) continue;
            /* Grow with the listing instead of reserving room for the largest
               folder the game might ever list (Data root with loose mods can
               hold tens of thousands of names). One entry is ~300 bytes, so a
               fixed 32768-slot array was a ~9 MB allocation per listing. */
            if (n == cap) {
                int next = cap < 65536 ? cap * 2 : cap + 65536;
                MEnt *grown = realloc(v, sizeof(MEnt) * (size_t)next);
                if (!grown) { closedir(d); goto out; }
                v = grown;
                cap = next;
            }
            MEnt *e = &v[n++];
            snprintf(e->name, sizeof e->name, "%s", de->d_name);
            e->attrs = attrs_of(&st);
            e->size = (uint64_t)st.st_size;
            e->mtime = st.st_mtime;
            e->pri = li;
        }
        closedir(d);
    }
out:
    if (n == 0) { free(v); return NULL; }
    qsort(v, (size_t)n, sizeof(MEnt), ment_cmp);
    /* Keep the first (highest priority) entry of each name. */
    int w = 0;
    for (int i = 0; i < n; i++) {
        if (w > 0 && !strcasecmp(v[w - 1].name, v[i].name)) continue;
        v[w++] = v[i];
    }
    *count = w;
    return v;
}

/* -------------------------------------------------------- 3. Call sites */

/* 3a. CreateFileA: reads only. Writes and non-Data paths are untouched. */

    /* Reads resolve across the mod roots before the real Data folder; writes,
       and any path outside Data, use the base path unchanged. */
    if ((fl & O_ACCMODE) == O_RDONLY && !(fl & (O_CREAT | O_TRUNC))) {
        char rel[1024], lhost[1024];
        if (modvfs_active() && host_data_rel(host, rel, sizeof rel) &&
            modvfs_find_data(rel, lhost, sizeof lhost)) {
            snprintf(host, sizeof host, "%s", lhost);
            exists = 1;
        }
    }
    if (fl & O_CREAT) mkdirs_for(host);

/* 3b. GetFileAttributesA. The mod lookup runs before the missing-path check
   because a file that only a mod root provides still has attributes. */

SHIM(GetFileAttributesA) {
    char host[1024], lhost[1024], rel[1024];
    struct stat st;
    /* rt_host_path fills host even when the real Data path does not exist, so
       the mod lookup must run before the missing-path check: a file that only
       a mod root provides still has attributes. */
    int mapped = rt_host_path(GSTR(ARG(0)), host, sizeof host);
    if (modvfs_active() && host_data_rel(host, rel, sizeof rel) &&
        modvfs_find_data(rel, lhost, sizeof lhost) && stat(lhost, &st) == 0)
        RET(attrs_of(&st), 1);
    if (!mapped || stat(host, &st)) {
        rt_set_last_error(c, ERROR_FILE_NOT_FOUND);
        RET(0xFFFFFFFFu, 1);
    }
    RET(attrs_of(&st), 1);
}

/* 3c. GetFileAttributesExA. */

SHIM(GetFileAttributesExA) {
    char host[1024], lhost[1024], rel[1024];
    struct stat st;
    uint32_t out = ARG(2);
    int ok = 0;
    int mapped = rt_host_path(GSTR(ARG(0)), host, sizeof host);
    if (modvfs_active() && host_data_rel(host, rel, sizeof rel) &&
        modvfs_find_data(rel, lhost, sizeof lhost) && stat(lhost, &st) == 0) ok = 1;
    else if (mapped && stat(host, &st) == 0) ok = 1;
    if (!ok) {
        LOG("GetFileAttributesExA failed: %s", GSTR(ARG(0)));
        rt_set_last_error(c, ERROR_FILE_NOT_FOUND);
        RET(0, 3);
    }
    M32(out) = attrs_of(&st);
    unix_to_filetime(st.st_mtime, out + 4);
    unix_to_filetime(st.st_mtime, out + 12);
    unix_to_filetime(st.st_mtime, out + 20);
    M32(out + 28) = (uint32_t)((uint64_t)st.st_size >> 32);
    M32(out + 32) = (uint32_t)st.st_size;
    RET(1, 3);
}

/* 3d. FindFirstFileA. When the directory is under Data, the listing is built
   from every layer; otherwise the plain opendir path is used. */

SHIM(FindFirstFileA) {
    char host[1024], rel[1024];
    rel[0] = 0;
    rt_host_path(GSTR(ARG(0)), host, sizeof host);
    GFind *g = calloc(1, sizeof *g);
    char *slash = strrchr(host, '/');
    if (slash) { *slash = 0; snprintf(g->dir, sizeof g->dir, "%s", host); snprintf(g->pat, sizeof g->pat, "%s", slash + 1); }
    else { strcpy(g->dir, "."); snprintf(g->pat, sizeof g->pat, "%s", host); }
    if (!strcmp(g->pat, "*.*")) strcpy(g->pat, "*");
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", g->dir);
    resolve_ci(dir);
    snprintf(g->dir, sizeof g->dir, "%s", dir);
    if (modvfs_active() && host_data_rel(g->dir, rel, sizeof rel)) {
        int count = 0;
        g->ents = modvfs_merge_dir(rel, &count);
        g->nent = count;
    }
    if (g->ents) {  /* merged listing of the Data subfolder across every layer */
        LOG("FindFirstFileA %s -> merged Data/%s/%s (%d entries)", GSTR(ARG(0)), rel, g->pat, g->nent);
        if (!find_next(g, ARG(1))) {
            free(g->ents);
            free(g);
            rt_set_last_error(c, ERROR_FILE_NOT_FOUND);
            RET(INVALID_HANDLE, 2);
        }
        RET(h_new(H_FIND, g), 2);
    }
    g->d = opendir(g->dir);
    LOG("FindFirstFileA %s -> %s/%s%s", GSTR(ARG(0)), g->dir, g->pat, g->d ? "" : " (no such folder)");
    if (!g->d || !find_next(g, ARG(1))) {
        if (g->d) closedir(g->d);
        free(g);
        rt_set_last_error(c, ERROR_FILE_NOT_FOUND);
        RET(INVALID_HANDLE, 2);
    }
    RET(h_new(H_FIND, g), 2);
}

/* ------------------------------------------- 4. Walking a merged listing */

static void find_fill(uint32_t out, uint32_t attrs, uint64_t size, time_t mtime, const char *name) {
    memset(MEM + out, 0, 320);
    M32(out) = attrs;
    unix_to_filetime(mtime, out + 4);
    unix_to_filetime(mtime, out + 12);
    unix_to_filetime(mtime, out + 20);
    M32(out + 28) = (uint32_t)(size >> 32);
    M32(out + 32) = (uint32_t)size;
    snprintf((char *)MEM + out + 44, 260, "%s", name);
}

static int find_next(GFind *g, uint32_t out) {
    if (g->ents) {
        while (g->ient < g->nent) {
            MEnt *e = &g->ents[g->ient++];
            if (fnmatch(g->pat, e->name, FNM_CASEFOLD)) continue;
            find_fill(out, e->attrs, e->size, e->mtime, e->name);
            return 1;
        }
        return 0;
    }
    struct dirent *de;
    while ((de = readdir(g->d))) {
        if (fnmatch(g->pat, de->d_name, FNM_CASEFOLD)) continue;
        char full[1400];
        struct stat st;
        snprintf(full, sizeof full, "%s/%s", g->dir, de->d_name);
        if (stat(full, &st)) continue;
        find_fill(out, attrs_of(&st), (uint64_t)st.st_size, st.st_mtime, de->d_name);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------- 5. attrs_of */

static uint32_t attrs_of(struct stat *st) {
    return S_ISDIR(st->st_mode) ? 0x10 : 0x80;
}
