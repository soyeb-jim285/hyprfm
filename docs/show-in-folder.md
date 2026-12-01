# Show in folder

Other applications ask a file manager to reveal a file through the freedesktop
`org.freedesktop.FileManager1` D-Bus interface: "Show in folder" in a browser's
download list, "Reveal in file manager" in editors and chat clients. While
HyprFM is running it answers those calls:

| Method | What HyprFM does |
| --- | --- |
| `ShowItems(uris, startup_id)` | Opens the folder of each item as a tab in the window last used (a tab already showing it is reused) and selects the last item. |
| `ShowFolders(uris, startup_id)` | Opens each folder as a tab. |
| `ShowItemProperties(uris, startup_id)` | Shows the Properties dialog for the last item over what the window shows. No tab is opened. |

Only the first HyprFM instance, the one that answers `hyprfm <path>` handoffs,
takes the name. If another file manager already owns
`org.freedesktop.FileManager1`, that one keeps getting the calls while it runs;
HyprFM waits in line and answers them once it has quit.

## Starting HyprFM on demand

A request that arrives while HyprFM is not running is handled by whichever file
manager has a D-Bus activation file for this name. HyprFM does not install one:
several file managers claim the name, and the bus would pick one of them
arbitrarily. To have such a request start HyprFM, add a user-level file, which
takes precedence over the system ones:

```ini
# ~/.local/share/dbus-1/services/org.freedesktop.FileManager1.service
[D-BUS Service]
Name=org.freedesktop.FileManager1
Exec=/usr/bin/hyprfm
```

Adjust `Exec` if HyprFM is installed elsewhere. To go back, delete the file.

## Flatpak

The Flatpak's D-Bus policy lets it own only names under its own application ID,
so inside the sandbox HyprFM cannot take `org.freedesktop.FileManager1`. To
allow it:

```sh
flatpak override --user --own-name=org.freedesktop.FileManager1 io.github.soyeb_jim285.HyprFM
```

## Limits

- Local paths only. Requests for `smb://`, `trash:///` and other URIs, or for a
  `file://` URI on another host, are ignored, so a request from another
  program cannot start a connection to a remote location. An absolute path that
  happens to be on a network or gvfs mount is opened like any other path.
- `startup_id` is ignored. A compositor that refuses to focus a window without
  the caller's activation token may leave the window where it was.
- Items in several folders open every folder, but only the last item named is
  selected.
- A hidden item is not selected while hidden files are not shown.
- `.` and `..` in a path are collapsed the way HyprFM's own navigation does, so
  `link/..` is resolved without looking at the link.
