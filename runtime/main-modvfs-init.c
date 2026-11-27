    /* The mod manifest (<game>/port/mods.txt) is read before any game file
       access so Data reads can resolve across the mod roots (modvfs.c). */
    { extern void modvfs_init(const char *); modvfs_init(g_game_dir); }
