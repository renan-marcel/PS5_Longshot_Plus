# RomFS mods

On the PS5, copy a mod such as `02-Interface.zip` to `/data/homebrew/PPSA99198/mods/`. Open Longshot's
settings menu, use L1/R1 to reach **Mods**, select a row with the D-pad, then press the confirm button to
toggle it between **Ativado** and **Desativado**. Each mod has an independent saved choice. The game saves
the choice immediately. Close and reopen the game to apply it.

On PC the default folder is `mods` beside the game. `HOS_MODS` overrides the root on both platforms. It names
the folder containing the mods. The empty Mods tab shows the effective folder. Leaving and reentering the
tab refreshes the catalog while the game's current RomFS index stays in use. The empty Mods tab prints the
effective folder path so the player can copy packages to the right location.

## What a file mod contains

A mod supplies replacement or additional RomFS files. Use either of these layouts:

- Folder: `mods/02-Interface/romfs/UI/icone.bin`
- ZIP: `mods/02-Interface.zip` containing `romfs/UI/icone.bin` or `Interface/romfs/UI/icone.bin`

Both examples serve `rom:/UI/icone.bin`. Each `.zip` or `.ZIP` is one catalog entry, with its filename as
the display name. No manifest is required. Paths are resolved against one RomFS root per ZIP. The game
must understand the assets at those paths. ExeFS-only packages and folders appear as **Incompatible**.
The game compiles its original instructions ahead of time, so it leaves out ExeFS patches.

Generate game-derived files from the player's own supported dump and keep them local. A recipe or an authored
example can be shared. Use separate copied saves when trying a real mod. Removing a mod does not undo
progress already saved with it.

## Discovery, toggles and precedence

- Mods can be nested up to four levels below the collection root, for example
  `mods/contents/<title id>/<name>/romfs`. Discovery skips dot-prefixed directories and stops descending
  once it finds a folder mod.
- A new ZIP starts **Disabled**. Existing folder mods start enabled unless their name or an ancestor starts
  with `-` or `_`. A saved toggle takes precedence over these defaults. Preferences live in
  `longshot_mods.ini` beside the title's settings file. Replacing a ZIP at the same relative path keeps
  its preference. The path, including the extension and any parent folders, identifies the mod.
- **Disabled · Restart to apply** means the mod is still loaded in the current session. Enabling a mod that
  was off at startup shows the same restart notice next to **Enabled**. Undoing the toggle clears the notice.
  A save error leaves the previous preference in place. A ZIP removed from the root drops from the catalog
  on refresh and from the index on the next start.
- Enabled, valid mods are sorted by their full relative paths, ignoring case. Names differing only by case
  are ordered by their original bytes. The last mod supplying a file wins. The same order applies to folder
  mods and ZIPs. Disabling the winner reveals the preceding replacement or the base file on the next start.
- RomFS lookup normalizes slashes and case. Use the game's spelling for portable files and directory
  listings. In folder mods, directory links are skipped and existing file links are still supported.

The loader extracts active ZIPs in blocks to `mod_cache/<slot>/` beside the mods folder, one slot per ZIP
(`HOS_MODS_CACHE` names another folder).
It supports Store and Deflate (inflated with zlib, `third_party/zlib`) and checks entry paths, expanded sizes and CRCs before publishing an
extraction. Limits are 16,384 entries, 32 directory levels, 512 MiB per file, 2 GiB of expanded RomFS
data and 3 GiB per ZIP. Encrypted, split and ZIP64 archives are unsupported. Archives with unsafe paths,
links, colliding names, ambiguous RomFS roots or damaged contents show a reason. Damage in a compressed
payload can be detected when the game first extracts the enabled ZIP.

An unchanged ZIP (same size, time and fingerprint) reuses its completed extraction. An updated ZIP is
extracted to `<slot>.tmp` and replaces its slot at the next start, so restart the game after updating one. Interrupted extractions are left out of the index. You can remove the
cache with the game closed to reclaim space from old versions and interrupted stages. The original ZIPs,
base files and saves stay in their own folders.

The same RomFS index serves replacements and directory extras with packed base data (`Data.idx` and
`Data/`) or loose files. Leave the testing override `HOS_FS_OVERLAY` unset when verifying mod precedence.

## Resource sizes and prompts

A replacement that needs more memory must also have a suitable resource size table, or the game may reject it or
wait at a loading screen. The loader selects **one** mod's table using the same order; it does not merge arbitrary
mods' tables together. Combine the required entries in the mod that wins.

`host/prompts.c` merges the button prompts' entries into that winning table, taking the larger size for each entry.
It uses the table name belonging to the game's own RomFS, not a different version's table in a mod. If the table
cannot be merged, it is used unchanged with the game's icons. The [README's Mods section](../README.md#mods) gives
the file and size details. `tests/test_mods_size_table.py` exercises this with made-up tables, including both open
orders, two versions and malformed tables. A successful fixture does not certify a real mod's assets or progression.

## An example exercised without the game

The JSON block is a readable recipe: each key is a relative file path and each value is its UTF-8 contents. It is
**test input, not a manifest understood by Longshot**. `tests/test_mods_size_table.py` copies these exact authored
files into a temporary folder, runs the real `host/mods.c` and `host/prompts.c` through the existing Linux filesystem
fixture, and reads the selected files. The fixture never starts the game or touches a player's folders.

<!-- romfs-example -->
```json
{
  "mods/01-example/romfs/Example/message.txt": "first mod\n",
  "mods/01-example/romfs/Example/only-first.txt": "kept from the first mod\n",
  "mods/02-override/romfs/Example/message.txt": "second mod\n",
  "mods/_disabled/romfs/Example/off.txt": "not enabled\n",
  "mods/contents/demo-title/00-nested/romfs/Example/nested.txt": "nested mod\n",
  "mods/contents/demo-title/00-nested/romfs/Example/message.txt": "nested mod wins by its full path\n",
  "mods/03-code-only/exefs/ignored.txt": "not a real patch; not loaded\n"
}
```
<!-- /romfs-example -->

`demo-title` and every `Example/...` path are invented. Installing these files in a real game does not demonstrate
randomized rewards or visible changes: the game does not request them.

Run from a source checkout on Linux with a C compiler:

```sh
python -I -B tests/test_mods_size_table.py
```

The example has these independently checked results:

| Operation | Expected result |
|---|---|
| Open `Example/message.txt` | The nested mod wins: `contents/demo-title/00-nested` sorts after `02-override`, despite `00-nested` |
| Open `Example/only-first.txt` | The first mod's non-conflicting file remains |
| Open `Example/nested.txt` | A nested mod is discovered |
| Open `Example/off.txt` or `ignored.txt` | No replacement: disabled mods and ExeFS content are not loaded |
| Open `example\\MESSAGE.TXT` | The same winner after slash/case normalization |
| Open `Example` or `Example/missing.txt` | No replacement file |
| Use the same files beside a fake game executable, with `HOS_MODS` unset | The same results from the default `mods` root |
| Disable `contents` and start a fresh fixture | `second mod` wins; the nested mod is absent |
| Also disable `02-override` and start a fresh fixture | `first mod` wins |
| Also disable `01-example` and start a fresh fixture | No replacement; the original game file would be used |

A final negative case points `HOS_MODS` at a single mod instead of the collection and checks that it does not load
that mod. The existing size-table checks still run afterwards. On Windows and macOS this driver's filesystem
fixture is explicitly skipped; its table-merge checks are separate. The ZIP tests run with `python -I -B tests/test_mods_zip.py` on Linux. They use authored loose and packed base
files and exercise the PS5 file-routing code.
