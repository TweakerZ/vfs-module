/* Mod VFS manifest: see modvfs.h. */
#define _GNU_SOURCE
#include "modvfs.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MODVFS_MAX_ROOTS 512

static char *g_root[MODVFS_MAX_ROOTS];
static int g_nroot;
static int g_revision;
static int g_loaded;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* A trimmed copy of the line, or NULL when it is empty. */
static char *dup_trim(const char *start) {
    const char *b = start;
    while (*b == ' ' || *b == '\t') b++;
    const char *e = b + strlen(b);
    while (e > b && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) e--;
    if (e == b) return NULL;
    size_t n = (size_t)(e - b);
    char *s = malloc(n + 1);
    if (!s) return NULL;
    memcpy(s, b, n);
    s[n] = 0;
    return s;
}

void modvfs_init(const char *game_dir) {
    pthread_mutex_lock(&g_lock);
    if (g_loaded) { pthread_mutex_unlock(&g_lock); return; }
    g_loaded = 1;

    char path[1200];
    const char *env = getenv("LB_MODS");
    if (env && *env) snprintf(path, sizeof path, "%s", env);
    else snprintf(path, sizeof path, "%s/port/mods.txt", game_dir ? game_dir : ".");

    FILE *f = fopen(path, "r");
    if (!f) { pthread_mutex_unlock(&g_lock); return; }

    char line[1200];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == '\n' || *s == '\r' || *s == 0) continue;
        if (!strncmp(s, "root=", 5)) s += 5;
        char *root = dup_trim(s);
        if (!root) continue;
        if (g_nroot < MODVFS_MAX_ROOTS) g_root[g_nroot++] = root;
        else free(root);
    }
    fclose(f);

    g_revision++;
    pthread_mutex_unlock(&g_lock);
}

int modvfs_active(void) { return g_nroot > 0; }

int modvfs_root_count(void) { return g_nroot; }

const char *modvfs_root(int index) {
    return index >= 0 && index < g_nroot ? g_root[index] : NULL;
}

int modvfs_revision(void) { return g_revision; }
