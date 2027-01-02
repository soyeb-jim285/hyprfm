# Choosing HyprFM features

These interfaces are experimental on `feature/plugin-architecture`. Existing
configurations start with the standard profile. The build determines which
modules are available; runtime preferences determine which ones start.

## Build profiles

Use a clean build directory for each package. For example:

```sh
cmake -S . -B build-minimal -G Ninja -DHYPRFM_PROFILE=minimal -DHYPRFM_VIEW_DETAILED=ON
cmake --build build-minimal --target hyprfm
build-minimal/src/hyprfm --list-plugins
```

`minimal` omits registered plugins by default. `standard` includes them when
available. `full` requires all of them, including Zig 0.17 for Ghostty. Explicit
`ON` or `OFF` values persist in the CMake cache. Set a flag to `AUTO` to follow
the profile again. For each ID below, uppercase the name, replace hyphens with
underscores and prefix `HYPRFM_`. For example, `preview-pdf` becomes
`HYPRFM_PREVIEW_PDF`. Test targets can still compile excluded source files;
use `-DBUILD_TESTS=OFF` when packaging.

An explicitly enabled sidebar section pulls in the sidebar when it is set
to `AUTO`. Disabling the sidebar removes automatic sections. Contradictory
explicit options fail configuration.

| IDs | What they control |
| --- | --- |
| `view-miller`, `view-detailed` | Optional views. Grid remains available when a saved view is missing. The picker supports Grid and Detailed. |
| `terminal`, `git` | Ghostty terminal panel and per-pane Git status badges. External terminal launchers remain usable. |
| `disk-usage`, `metadata` | Recursive size calculation and media metadata extraction. |
| `quick-preview`, `preview-pdf`, `thumbnails` | Spacebar overlay, PDF renderer, and image and directory thumbnails. |
| `preview-video` | FFmpeg video posters in file views and preview panels. Requires `thumbnails`. Media metadata remains independent. |
| `sidebar`, `devices`, `recents`, `bookmarks` | Quick Access, device list, recent-file history, and bookmarks including saved splits. Each section requires the sidebar. Ordinary split panes work independently. |
| `remote`, `cloud` | Network connection dialog and automatic rclone mounts. |
| `bulk-rename`, `search` | Multiple-item rename and recursive search. Single-item rename and folder filtering remain usable. |
| `archive` | Compression, automatic extraction, archive listing and password prompts. |
| `preview-text`, `preview-code`, `preview-markdown`, `preview-table` | Plain text and formatted JSON, syntax highlighting, rendered Markdown and CSV/TSV tables. The latter three require text. |
| `preview-font`, `preview-image` | Font samples and image display in Quick Preview and Miller. SVG and trash images also use thumbnails. |

## Startup preferences

In Settings → Plugins, **auto** follows the runtime profile. To choose by hand,
edit `config.toml`:

```toml
[plugins]
profile = "minimal"
enabled = ["view-detailed", "git", "community-copy-names"]
disabled = ["terminal"]
```

An explicit disable wins. A missing build dependency cannot be enabled by a
setting. Malformed plugin policy disables optional modules; repair the file
and restart. `--list-plugins` prints a JSON report without starting a window.
`--safe-mode` skips community discovery and primary-instance handoff.

If your minimal configuration previously enabled `thumbnails` for videos,
enable `preview-video` too. Its dependency brings in thumbnails automatically.

## Community API 1: copy selected items

Try the [example](../examples/copy-names.json) from the repository root:

```sh
hyprfm --install-plugin examples/copy-names.json
hyprfm --list-plugins
```

Set **Copy names as JSON** to **enabled** in Settings → Plugins after restarting,
then restart again. Alternatively add its ID to `enabled` before starting.
Right-click local files and choose **Plugin: Copy names as JSON**. The host
writes a JSON array of the selected names to the clipboard only on click.
Community plugins require an explicit enabled ID even under `full`.

Each package is one regular JSON file of at most 4 KiB with five fields:

* `api`: number `1`.
* `id`: `community-` followed by a lowercase letter and up to 47 more lowercase
  letters, digits or hyphens. Choose a unique ID. Preferences follow this ID.
* `name`: 1–40 ASCII letters, digits, spaces, dots, underscores or hyphens,
  starting with a letter or digit.
* `version`: three dot-separated integers of at most five digits each.
* `copy`: `names`, `paths`, `json-names` or `json-paths`. The first two join
  items with newlines; choose JSON for filenames containing newlines.

HyprFM validates and stores up to 32 local manifests under `community/` beside
`config.toml`. It accepts no shell commands, QML, libraries or remote URLs
as contributions. Inspect files before installing; there is no publisher
verification or automatic download. Installation, removal and changes to the
copy format clear any previous enablement. Close all windows to discard
previously loaded contributions.

```sh
hyprfm --update-plugin examples/copy-names.json
hyprfm --rollback-plugin community-copy-names
hyprfm --remove-plugin community-copy-names
```

Updates keep one previous version. The CLI affects the next startup.
See the [audit](plugin-architecture.md) for the remaining migration and
isolation work. Safe mode currently covers only registered features.

## Experimental JavaScript formatters on Linux

With Qt 6.6+ and `libseccomp` development files available, a standard or full build
also supports [a JavaScript example](../examples/format-names.json).
Use `-DHYPRFM_WORKERS=OFF` to exclude the interpreter worker or `ON` to require
it. The default `AUTO` excludes workers from minimal builds. Install with
`hyprfm --install-plugin examples/format-names.json`, restart, then select
**enabled** in Settings → Plugins. Restart to activate. Approval is tied to
the manifest contents. After a change, choose **auto** then **enabled** to
approve the new version. Review code and origin first.

Replace the `copy` field with `format`, a JavaScript function expression of
up to 2,048 UTF-16 units. Its only argument is an array of up to 100 selected
basenames. Return plain text of at most 160 UTF-16 units and six lines.
The host displays the result and asks before copying. Start with:

```js
names => names.slice().sort().join(', ')
```

Each click starts an interpreter process with a fresh environment. The worker
installs a kernel syscall allowlist before reading the request. Filesystem
access, networking, subprocess creation and executable mappings are denied.
Initialization failure blocks the action. The host accepts one outstanding
request per window and terminates the child after two seconds. The worker
has one CPU second and 512 MiB of address space. Crashes, timeouts and isolation
failures disable the formatter in that window. Invalid output can be retried.
The host checks approval before dispatch and before showing the result.
A single JSON request goes to stdin (32 KiB,
`api`, `names`, `format`); a single JSON response arrives on stdout (2 KiB,
`api`, `text`). Process lifetime identifies the request. No host objects or
file handles are offered to JavaScript. This experimental API has not had an
independent security audit.
