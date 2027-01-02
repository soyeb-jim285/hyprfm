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
| `quick-preview`, `preview-pdf`, `thumbnails` | Spacebar overlay, PDF renderer, and image, video and directory thumbnails. |
| `sidebar`, `devices`, `recents` | Navigation panel, device list and recent-file history. Devices and Recents require the sidebar. |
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
`config.toml`. It accepts no commands, scripts, QML, libraries or remote URLs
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
