# HyprFM modularity audit and migration plan

Baseline: `3c8e537`, version 0.7.1. Development branch: `feature/plugin-architecture`.
These are target boundaries. A row in the inventory does not imply a feature
is already independently installable.

## Evidence and scope

`python3 scripts/audit-architecture.py --check` inventories first-party C++,
headers, JS and QML. `--json` includes each file's proposed owner, direct
project includes, QML type references, context property candidates, producers
and test sources. The baseline has **105 files, 35 context names and 35 test
sources**. There are 37 CTest targets with the terminal off. Context matches
are lexical; property shadowing can overcount, and dynamic lookups, signals,
subprocesses and D-Bus messages require review. Vendored toml++, the Quill
and icons submodules, assets, themes, website, packaging and generated files
are outside the scanner. Treat Quill as a pinned, trusted UI dependency.

`src/main.cpp` constructs the application, instance socket, D-Bus service,
shared QML engine, providers and window factory. `src/qml/Main.qml` (4,876
lines, 27 candidate globals) coordinates focus, keyboard actions, tabs, split
panes, operations, settings and dialogs. `src/CMakeLists.txt` puts every
first-party QML type in one `HyprFM` module; the terminal is conditional.
Tests currently compile separate source lists. Removing one file can break
multiple harnesses even when the application links.

## Ownership and extraction risks

| Boundary | Current coupling and risk | Target and verification |
|---|---|---|
| Shell and startup | One engine with shared context, per-window child contexts. A primary instance restores and saves the first window. Other launches hand off paths. | Core owns the shell, tabs, focus, commands, instance socket, dependency diagnostics and fallback view. Test two windows, split panes, session restore and startup with no optional modules. |
| Files and navigation | `FileOperations` (3,217 lines) owns transfers, archive processes, trash and conflict handling. `FileSystemModel` (2,567) covers listing, watches, MIME, GIO and Git. Local, remote, trash, recents and search expose overlapping roles. | Keep path identity, listing, selection, clipboard, transfer validation, undo and confirmations in core. Expose immutable item records and host commands. Test cancellation, remote timeout, trash, URI normalization and undo. |
| Configuration | `ConfigManager` rewrites TOML; malformed input can be replaced on save. Static shortcuts and reconstructed session objects lose unknown entries. `TabModel` normalizes view IDs. | Preserve unrecognized tables, bindings and session data. Persist requested IDs independently of effective fallback. No changes to user files during discovery. Test full → minimal → full. |
| Terminal | `HYPRFM_TERMINAL` controls Ghostty, Zig, `util`, C++ and QML. Main, Settings and ContextMenu use an availability global. The user preference chooses the default launcher. | Trusted panel. Gate type registration and loading. External terminal remains available. Do not confuse a hidden panel with an unavailable plugin. Verify F4, split focus, paste confirmation and absence of Ghostty in minimal. |
| Git | Two `GitStatusService` instances per window. The listing calls the concrete class. Every delegate requires `gitStatus` and `gitStatusIcon`. | Per-pane provider behind a narrow interface. Disabled means no watchers or Git processes. Keep empty role values and test all delegates and search models. |
| Views | `FileViewContainer` lazily creates three types; `Main` repeats view dispatch. Toolbar, settings, tab restore and picker have separate mode assumptions. Miller (2,212 lines) consumes four additional models per window. | Registry of view factories. Grid is the initial guaranteed fallback. Contract: model and path, selection/cursor, focus/reveal, sort, zoom, context menu, keyboard, drag/drop, scroll and split identity. Test an unavailable requested view in both main and picker. |
| Previews | QuickPreview and Miller have separate UI paths. `PreviewService` and metadata also feed Properties. Grid and Detailed refer to PDF and thumbnail providers directly. | One content resolver per request, cancellable providers per format, separate preview surfaces. Keep icon fallback, bound decoded sizes, discard stale replies, never execute content. Test every consumer without each provider. |
| Sidebar and devices | Bookmarks and saved splits persist through config; recents has its own JSON. Device refresh uses UDisks, GIO, FUSE, async capacity probes and mount signals. | Host navigation entries plus optional sections for bookmarks, recents, devices and cloud. No mount probes or subscriptions when disabled. Verify stale replies, disconnect, re-mount and missing helpers. |
| Remote and cloud | `ensureMountedAndRun`, remote dialogs, rclone and GIO affect path handling. A slow mount can block the UI during simple path inspection. | Separate connection management from core URI recognition and safe mount classification. Preserve browsing of already-mounted paths with plugins off. Test absent binaries, failed authentication and stalled mounts. |
| Search | Recursive workers, result models and proxies are built twice per window. The live filter shares `SearchProxyModel` with search and picker. | Keep literal filtering in core. Make recursive search optional, cancel when leaving a pane, route updates by window and request ID. |
| Disk usage, archives and bulk rename | Selecting a directory can start a recursive scan. Archive/password UI and bulk rename delegate mutations to host operations. | Optional workers and dialogs. Keep size formatting and conflict/undo semantics in core. Disable hidden shortcuts, menu entries, dependency probes and background work together. |
| Desktop integration | FilePicker shares views; the portal is a separate process. `FileManager1` and the instance socket accept requests on different channels. | Keep desktop protocols separate from plugin IPC. Verify portal startup, private-bus handoff, reveal and local-only path validation. |
| Packaging | AppImage uses cached QML and an installed fallback. Nix and Flatpak vendor Ghostty; AUR currently depends on Zig. Flatpak can reach the host. | Test staged installs without a build tree, both cache modes, Qt 6.7.3, clean profile changes, and actual dependency/size differences. Never ship disabled QML left in a reused build directory. |

## Decisions

* **First-party:** statically linked, typed contributions. Build exclusion removes
  source, QML and optional dependencies. Runtime disablement skips construction.
  A default install keeps the existing feature set; minimal explicitly opts in;
  full requires all declared dependencies. Build choices bound runtime choices.
  A public Qt/C++ ABI would couple users to compilers and Qt versions. Revisit
  dynamic libraries only if independent native packaging becomes necessary.
* **Resolution:** stable lowercase IDs, API major, scope, dependencies and
  capabilities. Resolve before registration, dependencies first. Reject duplicates,
  cycles, unavailable requirements and incompatible versions with diagnostics.
  Explicit disable wins. Stop in reverse order or through QObject ownership.
  Restart for changes that affect registered QML types. No live unloading.
* **Community:** data-only contributions or a sandboxed worker. No third-party
  QML, native code, HTML, shell fragments or arbitrary image URLs in the host.
  Never discover executables from the current directory. Validate manifests and
  package paths before activation. Local installation requires explicit consent.
  A manifest is a request, not enforcement. If isolation cannot be established,
  block executable plugins, including in Flatpak where host access is possible.
* **Worker protocol:** private streams separate from `hyprfm.sock`, versioned
  handshake, bounded frames, request IDs, cancellation and deadlines, bounded
  concurrency, crash cutoff. No inherited home, D-Bus, display, network, secrets
  or ambient filesystem access. Broker read-only data for the current selection
  with per-plugin grants. Validate returned data and require core confirmation
  for proposed mutations. A registry requires signed metadata, archive traversal
  checks, rollback and revocation before automatic downloads are acceptable.
* **Recovery:** startup safe mode excludes community code and optional services.
  Always retain one usable view. Do not rewrite preferences on fallback. Surface
  unsupported, missing, disabled and failed states separately in Settings.

## Integration queue

All 27 open PRs at audit time are inputs to review, not automatic merge candidates.
Rebase only the relevant changes onto each contract.

| Area | PRs |
|---|---|
| Views, layout, picker and sorting | #87, #89, #90, #91, #109, #111, #113, #116, #130, #134 |
| Preview surfaces, formats and editing | #78, #95, #104, #118, #119, #120, #128 |
| Devices, cloud, performance | #41, #93, #99, #100, #131 |
| Terminal, themes, icons, file actions, packaging | #92, #85, #88, #117, #80 |

## Delivery gates

1. Protect saved state. Add an audit check for unclassified production files.
2. Introduce an authoritative registry, config profiles, dependency checks,
   safe mode, inspectable diagnostics and lifecycle tests.
3. Extract terminal and Git. Verify build exclusion, runtime disablement and
   equivalent behavior with legacy configuration.
4. Extract panels, services and providers. Check context producers and every
   remaining consumer after each change.
5. Extract views and previews. Test main, picker and split modes, including
   missing plugins and existing user sessions.
6. Add plugin settings, community SDK, examples, package management and isolated
   execution. Test denied access, malformed frames, timeouts and recovery.
7. Verify package variants, startup, memory, installed size and feature parity
   against the baseline. Publish measured results and remaining exceptions.

Each gate needs a review, regression tests and a reversible commit. Keep the
version and release workflows unchanged throughout development.
