# Adopting the VFS layered-mod layout

Audience: the sessions working on **Body Tool** (`bodyslide-android`),
**Skyrim Anim Tool** (`fnis-android`), **LOOT Android** (`loot-android`) and
**ReSaver** (`resaver-android`).

Canonical spec: `README.md` in this repository, plus the code in
`runtime/kernel32-vfs.c`. If this document and the code disagree, the code
wins.

## Why this matters

Skyrim Mod Loader no longer copies mods into `Data`. It keeps each profile's
mods on disk once and publishes them as **layered roots** in
`<game>/port/mods.txt`. The port's `kernel32` shim resolves reads across those
roots before the real `Data` folder.

Any tool that still assumes "a mod file is a file directly inside `Data`" will
miss mod-provided files. That is the only behaviour change to adopt; the tools
themselves keep their existing workflows.

## Layout

```
<game>/
  Data/                              real Data: vanilla files + direct writes
  port/
    mods.txt                         ordered list of roots, highest priority first
    save/
      Documents/Skyrim/              Plugins.txt, loadorder.txt   (canonical)
      Documents/My Games/Skyrim/     mirror
      AppData/Local/Skyrim/          legacy mirror
  mods/
    profiles/<profile>/<mod>/        a root; mirrors Data
      Textures/...
      Meshes/...
      Scripts/...
      SomeMod.esp
```

Each root contains what would otherwise sit directly in `Data`, so
`<root>/Textures/fire.dds` replaces `Data/Textures/fire.dds`. Mods live once
per profile; nothing is copied into `Data`.

### `port/mods.txt`

```
# Written by Skyrim Mod Loader. Highest priority first.
root=/storage/emulated/0/Games/Recomps/Skyrim/mods/profiles/Default/SkyUI
root=/storage/emulated/0/Games/Recomps/Skyrim/mods/profiles/Default/Unofficial Skyrim Patch
```

- One `root=<absolute path>` per line, highest priority first.
- Blank lines and `#` comments are ignored. A bare path is accepted as well as
  `root=`.
- A relative path resolves against `<game>`.
- The port parses the manifest once at startup, so manifest changes need a
  game restart.
- `LB_MODS` overrides the manifest path for desktop testing.
- The file is owned by Skyrim Mod Loader and is rewritten on every deploy.
  **Never write it** from a companion tool, and never cache it across a
  deploy.

## Read resolution

For a read of `<game>/Data/<rel>`:

1. Walk the roots in manifest order and return the first `<root>/<rel>` that
   exists.
2. Otherwise use `<game>/Data/<rel>`.

Directory listings (`FindFirstFile`) are merged from every root plus the real
`Data`, deduplicated case-insensitively by name, with the highest-priority
layer winning.

Writes **always** go to the real `Data`. Only read-only opens with no
create/truncate flag are redirected. Paths outside `Data` are untouched.

> **Important consequence.** If a root provides `FNIS.ini`, then writing
> `Data/FNIS.ini` does not change what the game reads: the root copy still
> shadows it. Write the winning root's copy, or ship the file in a mod zip.

## Plugins

- `Plugins.txt` is the active plugin list; `loadorder.txt` is the full order.
  Both use plain names with no `*` prefix.
- The game reads them from `port/save/Documents/Skyrim`. Skyrim Mod Loader
  also writes `port/save/AppData/Local/Skyrim` and
  `port/save/Documents/My Games/Skyrim` for older installs and the launcher.
  Read all three (canonical folder first) and write all three.
- `.esp`, `.esm` and `.esl` files may exist **only inside a root**, never in
  `Data`.

## Resolving from Kotlin

Parse the manifest, resolve a Data-relative path, and list a merged directory.
The same helper works for every tool.

```kotlin
class DataView(private val gameRoot: File) {

    /** Roots in manifest order, highest priority first. */
    val roots: List<File> = run {
        val manifest = File(gameRoot, "port/mods.txt")
        if (!manifest.isFile) return@run emptyList()
        manifest.readLines()
            .asSequence()
            .map { it.trim() }
            .filter { it.isNotEmpty() && !it.startsWith("#") }
            .map { line ->
                val value = if (line.startsWith("root=", ignoreCase = true)) {
                    line.substring(5).trim()
                } else {
                    line
                }
                val file = File(value)
                if (file.isAbsolute) file else File(gameRoot, value)
            }
            .distinctBy { it.canonicalPath }
            .toList()
    }

    /** The winning file for a Data-relative path, or null if no layer has it. */
    fun resolve(rel: String): File? {
        for (root in roots) {
            childCi(root, rel)?.let { return it }
        }
        return childCi(File(gameRoot, "Data"), rel)
    }

    /** Merged listing of a Data-relative directory; highest layer wins per name. */
    fun list(rel: String): List<File> {
        val layers = roots.mapNotNull { childCi(it, rel) } +
            listOfNotNull(childCi(File(gameRoot, "Data"), rel))
        val seen = LinkedHashMap<String, File>()
        for (dir in layers) {
            dir.listFiles()?.forEach { seen.putIfAbsent(it.name.lowercase(), it) }
        }
        return seen.values.toList()
    }

    /** Walks a relative path one segment at a time, matching names case-insensitively. */
    private fun childCi(base: File, rel: String): File? {
        var current = base
        for (part in rel.replace('\\', '/').split('/').filter { it.isNotEmpty() }) {
            val direct = File(current, part)
            current = if (direct.exists()) {
                direct
            } else {
                current.listFiles()?.firstOrNull { it.name.equals(part, ignoreCase = true) }
                    ?: return null
            }
        }
        return current.takeIf { it.exists() }
    }
}
```

Rules of thumb:

- **No manifest** means `roots` is empty, so `resolve`/`list` behave exactly
  like the old Data-only code. Keep that fallback; it makes the change
  low-risk.
- Re-create the view (or re-read `roots`) at the start of each user action, so
  a deploy that happened in another app is picked up.
- Don't cache resolved paths beyond one operation; a mod can be reordered or
  removed between runs.

## Per tool

### Body Tool (`bodyslide-android`)

**Today:** `MainActivity.dataRootFor()` picks one `ShapeData` folder, and the
native code (`resolveDataFile`, input NIF open in `bs_build.cpp`) joins every
`DataFolder`/data-file path onto that single `dataRoot`.

**Adopt:**

- Resolve every `DataFolder` / data-file lookup, and the input NIF, across the
  roots and then `Data`, instead of a single `dataRoot`.
- The BodySlide project itself may be installed as a mod (CBBE, HIMBO, refit
  packs), so when the user points at the game folder, look for
  `SliderSets`/`SliderPresets`/`SliderGroups`/`ShapeData` across the roots too.
- Keep writing a mod zip with game-relative paths (`meshes/...`). Never write
  into `Data`; the zip is the install unit and already fits the model.
- Short-term option that avoids native changes: build a merged `Data` view
  directory (symlinks, or copies) and keep passing one `dataRoot`. Long-term,
  pass the ordered root list into `resolveDataFile` / `resolvePathCI` and try
  each layer.

### Skyrim Anim Tool (`fnis-android`)

**Today:** `FnisDataRepository.load()` reads `FNIS.ini`, `PatchList.txt`,
`Alternate_AnimationGroups.txt`, `AnimVars.txt` and `FNIS_Templates.txt` from
one Data folder, and `IniWriter` writes `Data/FNIS.ini`.

**Adopt:**

- Read every FNIS file across the roots and then `Data`. FNIS Behavior is
  normally a mod, so `tools/GenerateFNIS_for_Users`, `scripts` and `meshes`
  may exist only inside a root.
- For `FNIS.ini`, resolve the winning path first (a root copy if one exists,
  else `Data`) and write there, or emit `FNIS.ini` inside the generated
  `Skyrim Anim.zip` so it installs as a mod. Do not assume
  `Data/FNIS.ini` is the copy the game reads.
- Keep the zip as the only artifact installed into the game; that already
  matches the layered model.

### LOOT Android (`loot-android`)

**Today:** `PluginScanner.scanPlugins(File(root, "Data"))` only sees real
`Data`, and the Python wrapper loads headers from
`os.path.join(data_dir, name)`. Plugin lists are written under
`save/AppData/Local/Skyrim`.

**Adopt:**

- Scan plugin files across the roots and then `Data`, deduplicating by name
  with the highest-priority copy winning.
- libloot resolves a plugin as `data_dir/name`, so a plugin that exists only
  in a root is invisible if you pass the real `Data`. Give libloot a merged
  plugin view: a temporary directory containing every discovered plugin file
  (symlink where the filesystem allows, else copy) and pass that as `dataDir`.
  Keep the real `gameRoot` and the real `localPath` for game detection and for
  writing the lists.
- Alternative: pre-resolve each plugin to an absolute path and extend
  `loot_android.py` to accept paths instead of joining `data_dir`.
- Write `Plugins.txt` and `loadorder.txt` to all three plugin folders, plain
  names, and keep the `.lootbak` backups.
- If two roots provide the same plugin name, sort only the highest-priority
  copy.

### ReSaver (`resaver-android`)

**No change.** It reads and writes `.ess` saves in the folder the user picks
and never touches `Data` or `port/mods.txt`. The VFS only affects `Data`
reads, so ReSaver is unaffected.

## Testing checklist

- **No manifest:** remove/rename `port/mods.txt` and confirm the tool behaves
  like the old Data-only build.
- **Root-only loose file:** a texture or mesh that exists only in a root is
  found by the tool and by the game.
- **Root-only plugin:** a plugin that exists only in a root appears in LOOT's
  list and sorts.
- **Duplicates:** the same file in two roots resolves to the higher-priority
  copy.
- **FNIS ini:** the edit lands in the copy the game actually reads.
- **Body build:** ShapeData and the input NIF are found from a root.
- **Plugin lists:** written to all three folders and readable on next launch.

## Gotchas

- Android shared storage is case-insensitive in practice; match names
  case-insensitively rather than relying on `File.exists()`.
- `mods.txt` is rewritten by Skyrim Mod Loader on every deploy. Read it, never
  write it.
- Don't copy mods into `Data` to "make them visible"; that recreates the
  problem the VFS removes.
- Paths outside `Data` are unchanged; only `Data` reads are layered.
- A manifest change takes effect after a game restart.