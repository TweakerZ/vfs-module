# Layered Data lookup for Skyrim Androidborn

This folder is the part of the modified port that makes mods load without
copying them into `Data`. A mod loader writes a manifest, the runtime layers
the listed folders under `Data`, and the game reads mod files through its
normal Win32 calls.

Confirmed working in game: loose files and plugins from the roots load.

## Files

| File | What it is |
| --- | --- |
| `runtime/modvfs.c` | Manifest reader. Parses `<game>/port/mods.txt` once at startup. |
| `runtime/modvfs.h` | Interface used by the kernel32 shim. |
| `runtime/kernel32-vfs.c` | Verbatim excerpt from `runtime/kernel32.c`: resolution, cache, merged directory listing, and the four call sites. Not a standalone compile unit. |
| `runtime/main-modvfs-init.c` | The single call in `main()` that loads the manifest before any file access. |
| `launcher/ModManifest.java` | Launcher-side reader for the same manifest. |
| `launcher/PluginRegistry.java` | Launcher-side plugin scan; lists `.esp`/`.esm` files that only exist in a root. |

## Manifest

`<game>/port/mods.txt`, one host path per line, highest priority first:

```
# highest priority first
root=/storage/emulated/0/Skyrim/mods/profiles/Default/SkyUI
root=/storage/emulated/0/Skyrim/mods/profiles/Default/Unofficial Skyrim Patch
```

Blank lines and `#` comments are ignored. A bare path is accepted as well as
`root=`. A relative path resolves against the game folder in the launcher;
`modvfs.c` stores the string as given and the runtime joins it with the game
directory. `LB_MODS` overrides the manifest path for desktop testing.

Skyrim Mod Loader extracts each profile's mods into
`<game>/mods/profiles/<profile>/<name>` and lists only the enabled ones, so
enabling or reordering is a manifest edit and no mod files are copied into
`Data`. Each profile owns its own library, so the same mod may appear in two
profiles as independent copies.

A root contains what would otherwise sit directly in `Data`, so
`<root>/Textures/fire.dds` replaces `Data/Textures/fire.dds`. Nothing is
copied. Removing a root from `mods.txt` (and restarting) removes the mod.

## Resolution

`host_data_rel()` reduces a host path to its `Data`-relative remainder. It
accepts three forms:

- `<game>/Data/Meshes/...` (absolute, preferred by some engine paths)
- `Data\Meshes\...` (the game opens most assets this way)
- `.\Data\Meshes\...`

Paths outside `Data` and paths above the game folder are left alone. This
matters: an earlier version only accepted the absolute form, and the game
then read the real `Data` folder for every asset, so mods never appeared even
though the launcher listed them.

For a read, `modvfs_find_data()` checks the roots in manifest order and
returns the first host path that exists, falling back to the real `Data`
path. Results (including misses) are cached in a 2048-slot table keyed by the
lowercased relative path, invalidated by `modvfs_revision()`.

`CreateFileA` applies the lookup only when the open is read-only and has no
create/truncate flag. Writes always go to the real `Data` path.

`GetFileAttributesA` and `GetFileAttributesExA` run the mod lookup before
the missing-path check, otherwise a file that only a root provides reports
as missing.

`FindFirstFileA` builds one listing for the `Data` subdirectory from every
root plus the real `Data`, sorts by name and then by layer, and keeps the
first entry per name. `FindNextFileA`/`FindClose` walk that array. A folder
that is not under `Data` keeps the ordinary `opendir` path.

## Integration

1. Add `modvfs.c` to the runtime build.
2. Call `modvfs_init(g_game_dir)` before the first file access, as in
   `main-modvfs-init.c`.
3. Add the four hooks from `kernel32-vfs.c` to the existing
   `CreateFileA`, `GetFileAttributesA`, `GetFileAttributesExA` and
   `FindFirstFileA` shims, and keep the merged-array branch in
   `FindNextFileA`/`FindClose`.
4. Call `modvfs_active()` first everywhere. With no manifest every hook is a
   no-op and behaviour is unchanged.

The excerpt assumes the port already has `rt_host_path()`, `resolve_ci()`,
and the `SHIM`/`ARG`/`GSTR`/`RET` macros used by the other kernel32 shims.
Nothing else from this port is required.

## Credits

- [Skyrim Androidborn](https://github.com/igortiburcio/skyrim_androidborn) by
  Igor Tiburcio Cavalcanti: the port this module was written for.
- VFS changes by [TweakerZ](https://github.com/TweakerZ), for
  [Skyrim Mod Loader](https://github.com/TweakerZ/Skyrim-Mod-Loader).

MIT licensed, see `LICENSE`.
