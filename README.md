<div align="center">

<img src="dist/io.github.soyeb_jim285.HyprFM.svg" width="96" alt="HyprFM logo"/>

# HyprFM

**A fast, keyboard-friendly file manager for Hyprland and Wayland desktops.**

[![License](https://img.shields.io/github/license/soyeb-jim285/hyprfm?style=flat-square)](LICENSE)
[![Release](https://img.shields.io/github/v/release/soyeb-jim285/hyprfm?style=flat-square)](https://github.com/soyeb-jim285/hyprfm/releases)
[![AUR](https://img.shields.io/aur/version/hyprfm-git?style=flat-square&logo=arch-linux)](https://aur.archlinux.org/packages/hyprfm-git)
[![Build](https://img.shields.io/github/actions/workflow/status/soyeb-jim285/hyprfm/build.yml?style=flat-square)](https://github.com/soyeb-jim285/hyprfm/actions)

</div>

---

HyprFM is a Qt6/QML file manager designed to feel native on Hyprland: lightweight, themeable, and built around fast keyboard navigation. It pairs a polished UI with the practical features power users expect, including Miller column view, kinetic scrolling, drag & drop, async operations, rich previews, and a TOML-based theme system.

<div align="center">

![HyprFM demo](docs/screenshots/demo.gif)
*Miller columns with a live preview pane, then bulk rename with its preview list*

</div>

<div align="center">

![Grid view](docs/screenshots/grid-view.png)
*Grid view with built-in icon set, themed sidebar, and live preview blur*

</div>

---

## 🧭 Contents

<!-- Heading emoji must not carry a U+FE0F variation selector. GitHub keeps it
     in the generated slug but percent-encodes it inside a link, so the two
     never match and the entry silently stops jumping. Verify with
     `gh api repos/OWNER/REPO/readme -H 'Accept: application/vnd.github.html'`
     after renaming a heading. -->

- [✨ Features](#-features)
  - [Views](#views)
  - [Navigation & input](#navigation--input)
  - [File operations](#file-operations)
  - [Look & feel](#look--feel)
  - [Integrations](#integrations)
- [📦 Installation](#-installation)
  - [Arch Linux (AUR)](#arch-linux-aur)
  - [Flatpak (self-hosted)](#flatpak-self-hosted)
  - [AppImage (any distro)](#appimage-any-distro)
  - [Nix (flake)](#nix-flake)
  - [Build from source](#build-from-source)
- [⌨ Keyboard shortcuts](#-keyboard-shortcuts)
  - [Navigation](#navigation)
  - [Views](#views-1)
  - [Tabs & windows](#tabs--windows)
  - [File operations](#file-operations-1)
- [⚙ Configuration](#-configuration)
- [🎨 Theming](#-theming)
  - [Light and dark](#light-and-dark)
- [🧱 Architecture](#-architecture)
- [🤝 Contributing](#-contributing)
- [📜 License](#-license)

---

## ✨ Features

### Views

- **Grid view** with adjustable column count (`Ctrl+Scroll` to zoom)
- **Detailed view** with sortable columns, image/video thumbnails, and folder item counts
- **Compact view** (`Ctrl+4`): small icons beside filenames, arranged in columns that fill downwards and scroll sideways
- **Miller columns** (`Ctrl+2`): parent · current · live preview, the macOS Finder favorite
- **Image and video thumbnails** in detailed and Miller views
- **Quick preview** (`Space`): full-screen overlay for images, video (poster frame), PDFs, e-books and comics (EPUB, MOBI, AZW/AZW3, FB2, CBZ/CBT, XPS/OXPS, DjVu), text and rendered Markdown, with metadata sidebar
- **Preview zoom**: 25–400% in quick preview and the Miller preview pane, with a slider, `Ctrl+Scroll`, and `Ctrl+0` to reset while the preview has focus. Zoom stays with that preview when switching files; magnified images and PDF pages scroll.
- **Computer**: open the sidebar shortcut or `computer:///` for drive cards with device icons, used-space bars, and free/total capacity. Double-click or press Enter to open a drive; its menu also offers mount and unmount actions.
- **Split pane** (`F3`): work in two directories side by side
- **Built-in terminal** (`F4`): a shell under the file view (in split view, each pane has its own, started in that pane's folder), on Ghostty's terminal core (libghostty-vt), with mouse selection, `Ctrl+Shift+C`/`Ctrl+Shift+V`, and mouse support for programs like htop and vim

<div align="center">

![Miller view](docs/screenshots/miller-view.png)
*Miller column view with rich text preview and syntax highlighting*

</div>

### Navigation & input

- **Full keyboard navigation**: arrows, vim-friendly shortcuts, type-ahead search
- **Tabs** with independent history per pane
- **Path bar** with breadcrumbs and inline editing: click the current folder or
  empty space, or press `Ctrl+L`. Type an absolute path, `~/...`, or a folder
  relative to the active pane; `Tab` completes suggestions, `Enter` opens the
  typed path, and `Esc` cancels.
- **Bookmarks sidebar** with drag-to-reorder, inline rename, and udisks2 device mounting
- **Kinetic wheel scrolling** with momentum and rubber-band overscroll
- **Rubber-band selection** in all views

### File operations

- **Async copy / move** via GIO with live progress, speed, ETA, and pause
- **Drag & drop** between panes, tabs, and external apps (Wayland-native)
- **Trash** with restore (XDG-compliant)
- **Bulk rename**: find/replace (plain or regex), prefix/suffix, numbered sequences
- **Compress / extract** archives
- **Open With** dialog populated from `.desktop` entries
- **Undo/redo** for file operations

### Look & feel

- **TOML themes** with live reload — 105 bundled themes, including the complete 95-theme Strata catalog
- **Strata icon pack** with theme-colored Lucide icons and 354 Catppuccin file-type icons; light/dark brand palettes or the theme accent
- **Configurable corner radius**, fonts, animation duration
- **Wayland compositor blur** on Hyprland plus native KWin blur on KDE Plasma

### Integrations

- **Optional native file chooser portal**: use HyprFM for Open/Save dialogs in portal-aware apps, with the same theme, sidebar and file views. See [setup and screenshots](docs/file-picker.md).

- **udisks2** mount/unmount of removable drives
- **gvfs / gio** for SFTP, SMB and MTP (the trash is read directly and does not need it)
- **Git status overlays** in file lists (modified, staged, untracked, …)
- **wl-clipboard** for the system clipboard on Wayland
- **bat** for syntax-highlighted text previews
- **md4c** for better Markdown previews (via `md2html`; without it Qt's own renderer is used, which handles raw HTML less well)
- **ffmpeg** for video poster thumbnails
- **Poppler** for PDF page previews
- **MuPDF** (`mutool`) for EPUB, MOBI, AZW, FictionBook, CBZ/CBT, and XPS previews
- **DjVuLibre** (`ddjvu`, `djvused`) for DjVu previews

<div align="center">

![Quick preview](docs/screenshots/quick-preview.png)
*Quick preview overlay (Space): image preview with full metadata sidebar*

</div>

---

## 📦 Installation

### Arch Linux (AUR)

```bash
yay -S hyprfm-git
```

The PKGBUILD pulls latest `main`, builds with Ninja + parallel jobs + tests disabled, and installs to `/usr/bin/hyprfm`.

### Flatpak (self-hosted)

HyprFM publishes a signed Flatpak repository at `hyprfm.soyebjim.me`. Because HyprFM depends on the KDE Platform runtime from Flathub, the Flathub remote must exist at the **same scope** you install into. For `--user` installs, that means a `--user` Flathub remote. Add both remotes once and install:

```bash
# Flathub at user scope (provides org.kde.Platform)
flatpak remote-add --user --if-not-exists \
    flathub https://dl.flathub.org/repo/flathub.flatpakrepo

# HyprFM repo
flatpak remote-add --user --if-not-exists \
    hyprfm https://flatpak.hyprfm.soyebjim.me/hyprfm.flatpakrepo
flatpak install --user hyprfm io.github.soyeb_jim285.HyprFM
```

If you'd rather install system-wide, drop every `--user` flag and prefix with `sudo`; system Flathub is already configured on most distros.

Updates arrive via the usual `flatpak update`. The repo is signed with a GPG key committed at [`public-key.asc`](https://github.com/soyeb-jim285/hyprfm-flatpak-repo/blob/main/public-key.asc); Flatpak verifies every download against it automatically.

Each tagged release also attaches an `HyprFM-vX.Y.Z-x86_64.flatpak` bundle to the GitHub release for users who want a single-file install without adding a remote.

### AppImage (any distro)

```bash
curl -LO "$(curl -fsSL https://api.github.com/repos/soyeb-jim285/hyprfm/releases/latest \
    | grep -o 'https://[^"]*\.AppImage')"
chmod +x HyprFM-*.AppImage
./HyprFM-*.AppImage
```

The asset name carries the version, so grab the current one from the
[releases page](https://github.com/soyeb-jim285/hyprfm/releases/latest) if you would rather not pipe through `curl`.

The AppImage is fully self-contained. You do not need a system Qt installation.

### Nix (flake)

```bash
nix run github:soyeb-jim285/hyprfm
```

Or pull it into a system/home-manager flake:

```nix
{
  inputs.hyprfm.url = "github:soyeb-jim285/hyprfm";
}
```

then reference `hyprfm.packages.<system>.default` in `environment.systemPackages` / `home.packages`, or add `hyprfm.overlays.default` to `nixpkgs.overlays` and use `pkgs.hyprfm`, built against your own nixpkgs. The package version is parsed straight from `CMakeLists.txt`, so it always tracks the tree it's built from.

Both work on stable NixOS as well as unstable. The built-in terminal needs Zig 0.17, which only nixos-unstable has; on a stable nixpkgs the flake takes Zig from its own pinned nixpkgs. If you also set `inputs.hyprfm.inputs.nixpkgs.follows` to a stable nixpkgs, Zig 0.17 isn't available anywhere, so HyprFM builds without the terminal and Nix prints a warning.

The package bundles the tools HyprFM shells out to, including archive handling,
previews, search and the gvfs client module, so nothing else has to be
installed alongside it.

It cannot bundle the gvfs daemon. `gvfsd` and its backends are D-Bus-activated
per-session services, so they come from the session rather than from an
application's closure. On NixOS:

```nix
services.gvfs.enable = true;
```

Without it the Trash still works, because HyprFM reads the trash directories
directly, but the Network sidebar (`sftp://`, `smb://`, `mtp://`) has nothing to
connect to. On a non-NixOS host the distro's own gvfs covers this.

### Build from source

```bash
git clone --recursive https://github.com/soyeb-jim285/hyprfm.git
cd hyprfm
cmake -B build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTS=OFF
cmake --build build --parallel
./build/src/hyprfm
```

> **Note:** the `--recursive` flag is important: HyprFM uses Git submodules for the [Quill](https://github.com/soyeb-jim285/quill) component library and the [quill-icons](https://github.com/soyeb-jim285/quill-icons) icon set.

#### AppImage from source

To build a self-contained AppImage from the current checkout, useful for testing a fix that is on `main` but not yet released:

```bash
./scripts/build-appimage-local.sh
```

The result lands in `build/packages/HyprFM-<version>-x86_64.AppImage`. The script downloads checksum-verified, pinned linuxdeploy tools into `build/appimage-tools/`, bundles Qt and its library dependencies, and requires the app to stay running during a ten-second offscreen startup check. It needs `curl` or `wget`, `sha256sum`, `timeout` and `rg` on top of the build dependencies below. `JOBS=2` is the default to keep memory use bounded.

A local AppImage needs a glibc at least as new as its build host. Build on Ubuntu 22.04 using the existing **Build → Run workflow** CI job for the release-compatible AppImage; an Arch-built image is for testing on current distributions. Preview/archive/clipboard command-line tools still come from the host.

#### Flatpak and Nix pre-release testing

Run these from the checkout after `git submodule update --init --recursive`:

```bash
# KDE runtime and SDK (once); use either native flatpak-builder or org.flatpak.Builder.
flatpak install --user flathub org.kde.Platform//6.9 org.kde.Sdk//6.9
./scripts/build-flatpak-local.sh
flatpak install --user ./build/packages/HyprFM-testing-x86_64.flatpak
flatpak run --branch=testing io.github.soyeb_jim285.HyprFM

# Build the local flake, not the published GitHub source.
nix build .#hyprfm --out-link build/result-nix --max-jobs 1 --cores 2
./build/result-nix/bin/hyprfm
```

The Flatpak script snapshots tracked working files and both submodules, including uncommitted edits, and exports an unsigned bundle on the `testing` branch. New source files must be added to Git's index before building. It leaves the release manifest's source tag intact. Build output and the local OSTree repository are under `build/`.

On a non-NixOS host, if the Nix app stays running without showing a window, test with `QT_QUICK_BACKEND=software ./build/result-nix/bin/hyprfm`. Hardware rendering requires a graphics-driver setup compatible with the Nix Qt libraries.

The Flatpak and Nix recipes build the built-in terminal (they bring their own Zig 0.17). The local AppImage includes it when Zig 0.17 is installed. Test file browsing, all three views, copy/move/trash/restore, archives, previews, clipboard and opening files in host apps in each format; network mounts need the session's GVFS services. The native file chooser portal needs host-side installation/configuration and is not registered by running an AppImage or installing a Flatpak.

#### Dependencies

| | Packages |
|---|---|
| **Required (build)** | `cmake`, `ninja`, `qt6-base`, `qt6-declarative`, `qt6-svg` |
| **Built-in terminal (build)** | `zig` 0.17 and network access during the build: CMake downloads a pinned Ghostty commit and Zig fetches its dependencies. Without `zig` on `PATH` the terminal is left out; `-DHYPRFM_TERMINAL=OFF` leaves it out on purpose. |
| **Required (runtime)** | `qt6-base`, `qt6-declarative`, `qt6-svg`, `qt6-wayland`, `glib2`, `xdg-utils` |
| **Archives** | `tar`, `gzip`, `bzip2`, `xz`, `zstd`, `zip`, `unzip`, `p7zip` (`7z`), `libarchive` (`bsdtar`). Compress and extract call these by name, so a missing one only breaks that format. |
| **Optional** | `kwindowsystem` / `KF6WindowSystem` (native KDE blur), `wl-clipboard` (clipboard on Wayland), `fd` (fast search), `bat` (syntax highlighting), `md4c` (rendered Markdown previews via `md2html`; see the note below), `git` (git status overlays), `gvfs` (SFTP/SMB/MTP; not needed for the trash), `gvfs-smb` (SMB), `gvfs-mtp` (Android/MTP phones), `ffmpeg` (video thumbnails), `exiftool` (metadata sidebar), `udisks2` (device mounting), `poppler` / `poppler-utils` (PDF previews via `pdftoppm`), `mupdf` (`mutool` for EPUB/MOBI/FB2/CBZ/XPS previews), `djvulibre` (`ddjvu`/`djvused` for DjVu previews) |

A note on Markdown previews: `md2html` ships in the `md4c` package on Arch
and Alpine, and in `pkgs.md4c` on Nix. Debian and Ubuntu package md4c's
libraries but **not** its command line tool, and Fedora has no md4c binary
package either, so on those distributions build `md2html` from
[md4c](https://github.com/mity/md4c) if you want rendered Markdown. Without
it, `.md` files fall back to `bat` and show as highlighted source, exactly
as they did before. The Flatpak bundles `md2html` itself, so no extra
install is needed there.

---

## ⌨ Keyboard shortcuts

### Navigation

| Shortcut | Action |
|----------|--------|
| `Return` / `Double-click` | Open file or directory |
| `Backspace` / `Alt+Up` | Parent directory |
| `Alt+Left` / `Alt+Right` | Back / Forward in history |
| `Alt+Home` | Home directory |
| `Ctrl+L` | Focus path bar |
| `Ctrl+F` | Search |
| `F5` | Refresh |
| `Ctrl+Return` | Open in a new tab |
| `Ctrl+Shift+Return` | Open in the split pane |
| `Ctrl+D` | Add the selected folder (or the current one) to Favourites; also in the right-click menu |
| `Type any letter` | Type-ahead jump to file |

### Views

| Shortcut | Action |
|----------|--------|
| `Ctrl+1` | Grid view |
| `Ctrl+2` | Miller column view |
| `Ctrl+3` | Detailed view |
| `Ctrl+4` | Compact view |
| `Ctrl+Scroll` | Zoom the file view under the pointer (Grid icons 32–512 px, or row height in Compact, Detailed and Miller; Grid icons also `Ctrl+Alt++` / `Ctrl+Alt+-`, and `Ctrl+Alt+0` to reset); zoom content over a preview |
| `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Increase / decrease / reset interface text size; in a focused preview they zoom the preview instead |
| `Ctrl+Shift+Scroll` | Resize interface text across the window (Grid icons keep their size; the cells grow with the text) |
| `Space` | Quick preview |
| `F3` | Toggle split pane |
| `F4` | Toggle the active pane's built-in terminal; each split pane has its own |
| `F9` | Toggle sidebar |
| `Ctrl+H` | Toggle hidden files |
| `Ctrl+Shift+B` | Toggle transparency |
| `F6` / `Shift+F6` | Focus next / previous pane |
| `Ctrl+Left` / `Ctrl+Right` | Move focus between Miller columns; Ctrl+Left returns from preview without changing the folder |
| `Ctrl+Shift+C` / `Ctrl+Shift+X` | Copy / move the selection into the other split pane |
| `Ctrl+Alt+Left` / `Ctrl+Alt+Right` | Focus left / right pane |
| `Ctrl+,` | Settings |
| `Ctrl+Shift+,` | Open `config.toml` in your editor |
| `Ctrl+?` | Keyboard shortcut reference |

Mouse and touchpad wheel input, independent preview zoom, Compact's sideways
scrolling, extra-pane transfers, and terminal-aware key routing work across
views. Pane shortcuts leave editors and dialogs alone. Closing the active extra
pane keeps its folder and file selection. Each split pane has its own terminal
under it: `F4` or Open in Terminal starts it in that pane's folder, reopening it
takes its shell to that pane's current folder, clicking into a terminal makes its
pane active, and closing the split closes the other pane's terminal with it.
Explicit shortcut customizations remain in effect.

Code previews choose a light or dark syntax palette with the app theme and refresh
when the theme changes. Computer's List and Column drive cards have a bounded width,
and their capacity bars use the sidebar's track and warning colors.

### Tabs & windows

| Shortcut | Action |
|----------|--------|
| `Ctrl+T` | New tab |
| `Ctrl+W` | Close tab |
| `Ctrl+Shift+T` | Reopen closed tab |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | Next / previous tab |
| `Ctrl+PgDown` / `Ctrl+PgUp` | Next / previous tab |
| `Alt+1` … `Alt+8` | Jump to tab 1-8 |
| `Alt+9` | Jump to the last tab |
| `Ctrl+Alt+N` | New window |

Launching `hyprfm` while it is already running opens another independent
window. The one exception is `hyprfm <path>`, which forwards the path to the
running window as a new tab, so desktop launchers and `xdg-open` keep behaving
as expected. Pass `--new-window` (or `-n`) to get a separate window for a path
too. `hyprfm <folder> <folder>` opens the two side by side in a split view,
reusing a tab already showing that pair.

Only the first window keeps the saved session (tabs + window geometry);
additional windows start fresh and leave it untouched.

Home in the sidebar, other quick-access entries, bookmarks, and mounted drives
open in the active pane and keep an existing split. The toolbar Home button
and Home keyboard shortcut show Home across the full window.

Right-click empty space in a split and choose **Save Split to Bookmarks**, or
select two folders and choose **Save as Split View**, to keep both paths and
their orientation as one bookmark. Split bookmarks can be
renamed, reordered alongside folder bookmarks, and removed from the sidebar.
Clicking one opens both panes together. Existing saved splits are included in
Bookmarks automatically, retaining their names and orientation.

Run `hyprfm --help` for the full list of flags and environment variables.

### File operations

| Shortcut | Action |
|----------|--------|
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` | Copy / Cut / Paste |
| `Ctrl+A` | Select all |
| `Ctrl+Z` / `Ctrl+Shift+Z` | Undo / Redo |
| `F2` | Rename in place (Enter applies, Escape cancels); several selected files open Bulk Rename |
| `Delete` | Move to trash |
| `Shift+Delete` | Permanent delete |
| `Ctrl+Shift+N` | New folder, named in place (Escape keeps "New Folder") |
| `Ctrl+N` | New file, named in place |
| `Alt+Return` | Properties |
| `Ctrl+Alt+T` | Open terminal here (`$TERMINAL`, or the built-in one with `builtin_terminal = true`) |
| `Shift+F10` | Context menu |

Shortcuts can be remapped in `~/.config/hyprfm/config.toml` under the `[shortcuts]` section (see the generated `config.toml.sample` for the full key list). Fixed: `Backspace`, `Alt+1`…`Alt+9`, `Ctrl+PgUp`/`Ctrl+PgDown`, `Ctrl+Scroll`, `Escape`, `Menu`.

---

## ⚙ Configuration

Config lives at `~/.config/hyprfm/config.toml`. On first run HyprFM writes it fully commented; changing settings inside the app rewrites the file without comments, so `~/.config/hyprfm/config.toml.sample` (regenerated on every start) is the always-documented reference.

```toml
[general]
# theme = "catppuccin-mocha"   # active theme; filename in themes/ without .toml
                               # "pywal" follows ~/.cache/wal/colors.json live
light_theme = "catppuccin-latte"  # the toolbar sun/moon button and the Dark
dark_theme = "catppuccin-mocha"   # Mode switch in Settings flip between these
icon_theme = "Strata"          # bundled icons; installed icon packs also work
file_icon_colors = "brand"      # Strata file icons: brand | theme
font_family = ""               # UI font; empty = desktop font
font_size = 0                  # UI text size in points; 0 = desktop size
default_view = "grid"          # grid | detailed | miller | compact
compact_full_names = false    # widen Compact columns to show complete filenames
show_hidden = false
builtin_terminal = false       # Open in Terminal uses the F4 panel instead of $TERMINAL
dependency_startup_check = true # warn on startup when a required tool is missing
sort_by = "name"               # name | size | modified | type
sort_ascending = true
remember_sort_per_folder = true

[sidebar]
position = "left"
width = 200
visible = true
# Quick-access entries to hide. Valid names:
# "Home", "Computer", "Recents", "Trash", "Network", "Pictures", "Downloads"
hidden_quick_access = []

[appearance]
radius_small = 4
radius_medium = 8
radius_large = 12
transparency_enabled = true    # needs compositor blur rules to look good
transparency_level = 1.0       # 0.0 transparent .. 1.0 opaque
animations_enabled = true
anim_duration_fast = 100       # ms
anim_duration = 200
anim_duration_slow = 350
anim_curve_enter = "OutCubic"  # Qt easing name, or "Bezier"
anim_curve_exit = "InCubic"
anim_curve_transition = "Bezier"

[window]
# show_controls = false        # unset = only when the compositor draws no decorations
button_layout = ":minimize,maximize,close"   # ":" splits left from right side

[list_view]
# Columns in the detailed view, in display order ("name" is always first).
# Right-click the header to toggle columns, drag headers to reorder, drag a
# header's right edge to resize. Available: size, modified, type, permissions,
# owner, group, created, accessed, extension, mime, git, symlink
columns = ["name", "size", "modified", "type"]
column_widths = { size = 110, modified = 140, type = 80 }

[miller_view]
# Column widths as fractions of the view; the preview column takes the rest.
# Drag the lines between columns to change them (each keeps at least 12%).
parent_fraction = 0.2
current_fraction = 0.5

[bookmarks]
# paths = ["~/Documents", "~/Downloads", "~/Pictures", "~/Projects"]   # unset = XDG user folders
names = { "~/Projects" = "Work" }   # optional display names (right-click → Rename)

[[context_menu.actions]]          # extra right-click entries; %f = path, runs per item
name = "Optimize PNG"
command = "oxipng -o 4 %f"
types = ["png"]                     # "*", "dir", extension, or MIME ("image/*")
shortcut = "Ctrl+E"                 # optional; runs the action on the selection

[shortcuts]
# Override any shortcut. Examples:
# rename       = "F2"
# new_tab      = "Ctrl+T"
# miller_view  = "Ctrl+2"
```

---

## 🎨 Theming

For theme-aware folder and file icons, select **Strata** under Settings →
Look & Feel → Icon Pack. **File icon colors** switches between brand palettes
and the theme accent. See the [icon pack notes](src/icons/README.md).

Themes are plain TOML files. Nothing is hardcoded in the binary. The ten original
themes and all 95 Strata themes ship in `/usr/share/hyprfm/themes/*.toml`.
Strata themes use `strata-` names, such as `strata-tokyo-night`,
`strata-catppuccin-frappe`, `strata-azure-glow`, and `strata-nord-light`. Choose
them in Settings → Appearance, or set `theme = "strata-tokyo-night"` under
`[general]`. See the [theme catalog notes](themes/README.md) for the color
mapping, terminal palettes, source, and licensing. Copy any theme as a starting
point:

```sh
cp /usr/share/hyprfm/themes/catppuccin-mocha.toml ~/.config/hyprfm/themes/mytheme.toml
```

`~/.config/hyprfm/themes/` is created on first run and searched first, so a file
there shadows a bundled theme of the same name. Every `*.toml` in either
directory appears in the theme picker. Select it there, or set it in config:

```toml
[general]
theme = "mytheme"
```

A theme is just a colour table, and any key you omit falls back to the default:

```toml
[colors]
base    = "#1e1e2e"
mantle  = "#181825"
crust   = "#11111b"
surface = "#313244"
overlay = "#45475a"
text    = "#cdd6f4"
subtext = "#bac2de"
muted   = "#6c7086"
accent  = "#89b4fa"
success = "#a6e3a1"
warning = "#f9e2af"
error   = "#f38ba8"
```

`~/.config/hyprfm/themes/example.toml.sample` is rewritten on every start with
the same table plus a comment per colour, so the directory documents itself.

Themes reload live on save.

### Light and dark

Name two themes as a pair, and the sun/moon button in the toolbar (or the Dark
Mode switch in Settings) flips between them:

```toml
[general]
light_theme = "rose-pine-dawn"
dark_theme = "rose-pine"
```

Both are dropdowns under Settings, so you can set them there instead. `theme`
is whichever one is currently in effect.

HyprFM does not watch your desktop for light/dark changes. If you want it to
follow a system-wide toggle, have that toggle rewrite `theme` in
`config.toml`: the file is watched and the new theme applies immediately, with
no restart and no need for HyprFM to be running at the time.

```sh
sed -i 's/^theme = .*/theme = "rose-pine-dawn"/' ~/.config/hyprfm/config.toml
```

The only time the desktop is consulted is the very first launch, when there is
no `theme` yet: HyprFM asks the XDG desktop portal whether you prefer light or
dark so the initial theme matches rather than always starting dark.

---

## 🧱 Architecture

HyprFM is a three-layer Qt6 application:

- **QML frontend** (`src/qml/`): all rendering. `Main.qml` wires tab state, selection, and shortcuts. Views (`FileGridView`, `FileDetailedView`, `FileMillerView`) are switched by `FileViewContainer`. The [Quill](https://github.com/soyeb-jim285/quill) component library provides themed Buttons, TextFields, Cards, etc.
- **C++ backend** (`src/models/`, `src/services/`, `src/providers/`): `QAbstractListModel` subclasses for files, tabs, bookmarks, devices. Async services for clipboard, file operations, search, disk usage, previews. Exposed to QML via `setContextProperty`.
- **System layer**: GIO (`GioTransferWorker`) for transfers, UDisks2 over DBus for devices, `wl-copy` for clipboard.

---

## 🤝 Contributing

Issues and PRs welcome! A few notes:

- Tests are off in the build recipe above; configure with `-DBUILD_TESTS=ON` and run `ctest --test-dir build`
- Pull requests are built and tested automatically by the `Build` workflow
- Match the existing code style (4-space indent for QML and C++)
- The project uses Git submodules, so run `git submodule update --init --recursive` after pulling
- AppImage builds are produced automatically on `v*` tags by the GitHub Actions workflow

---

## 📜 License

[MIT](LICENSE) © Soyeb Pervez Jim

Built with [Qt 6](https://www.qt.io/) · Icons from [Lucide](https://lucide.dev/) · Inspired by macOS Finder, Nautilus, and Dolphin.
