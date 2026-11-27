/* Layered Data folder ("mod VFS").
 *
 * A mod loader writes an ordered list of mod roots to <game>/port/mods.txt,
 * highest priority first, one "root=<absolute host path>" per line (a bare
 * path is accepted too; blank lines and #comments are ignored). Each root
 * holds the files that would otherwise sit directly in the game's Data
 * folder, so a root's "Textures/fire.dds" overrides Data/Textures/fire.dds.
 *
 * Reads of <game>/Data/... then resolve across the mod roots in order and
 * fall back to the real Data folder, and Data directory listings are merged
 * with the highest priority name winning. Nothing is ever copied into Data;
 * profiles and load order are just the manifest.
 *
 * With no manifest (or no roots) every lookup falls through to Data, so the
 * runtime behaves exactly as it did before. LB_MODS overrides the manifest
 * path (desktop testing). */
#pragma once

#include <stddef.h>

/* Reads the manifest once; later calls do nothing. Safe from any thread. */
void modvfs_init(const char *game_dir);

/* True when the manifest listed at least one mod root. */
int modvfs_active(void);

/* Number of mod roots and the absolute host path of one (NULL if out of range). */
int modvfs_root_count(void);
const char *modvfs_root(int index);

/* Bumped when the manifest is loaded; used to invalidate resolution caches. */
int modvfs_revision(void);
