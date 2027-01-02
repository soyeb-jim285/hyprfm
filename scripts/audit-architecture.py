#!/usr/bin/env python3
"""Inventory first-party production units and direct source dependencies.

Run from any directory. --json gives the per-file graph; --check fails on an
unassigned production file. Neither option requires a configured build.
"""
import argparse
import json
import re
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GROUPS = {
    "host": "main configmanager desktopcolorscheme themeloader runtimefeaturesservice dependencychecker sessionstate",
    "files": "filesystemmodel filesystemtasks networkmounts gvfsuri xdgtrash clipboardmanager draghelper fileoperations giotransferworker undomanager",
    "navigation": "tabmodel tablistmodel searchproxymodel",
    "desktop": "filepicker filemanagerservice portal",
    "shell": "Main FilePicker Theme QuillThemeBinding Toolbar Breadcrumb SettingsPanel KeyboardShortcutsDialog MissingDependenciesDialog ShortcutTip HoverRect ConfirmDialog Toast OperationsBar ContextMenu FileDropArea StatusBar",
    "view-host": "FileViewContainer KineticWheelScroller RubberBand",
    "view-grid": "FileGridView",
    "view-detailed": "FileDetailedView DetailedPane",
    "view-miller": "FileMillerView MillerPane",
    "sidebar": "Sidebar bookmarkmodel",
    "devices": "devicemodel",
    "recents": "recentfilesmodel",
    "search": "searchresultsmodel searchservice SearchBar FilterPanel",
    "terminal": "terminalview TerminalPanel",
    "git": "gitstatusservice",
    "preview": "previewservice PreviewLoader QuickPreview CsvTable",
    "metadata": "metadataextractor",
    "thumbnail": "thumbnailprovider",
    "icons": "iconprovider",
    "pdf": "pdfpreviewprovider",
    "disk-usage": "diskusageservice",
    "remote": "remoteaccessservice RemoteConnectDialog",
    "cloud": "rcloneservice cloudmounts",
    "archive": "archivepassword ArchivePasswordDialog",
    "bulk-rename": "BulkRenameDialog",
}
OWNERS = {name: group for group, names in GROUPS.items() for name in names.split()}


def source_files():
    for base in ("src", "plugins", "sdk"):
        for path in sorted((ROOT / base).rglob("*")):
            rel = path.relative_to(ROOT)
            if set(rel.parts) & {"Quill", "icons", "third_party"} and rel.parts[:1] == ("src",):
                continue
            if path.suffix in (".cpp", ".h", ".qml", ".js") and path.is_file():
                yield rel


def inventory():
    files = list(source_files())
    qml = {p.stem: p for p in files if p.suffix == ".qml"}
    contexts = {}
    texts = {p: (ROOT / p).read_text() for p in files}
    for path, text in texts.items():
        for key in re.findall(r'setContextProperty\("(\w+)"', text):
            contexts.setdefault(key, []).append(str(path))
    rows = {}
    for path, text in texts.items():
        owner = OWNERS.get(path.stem, "UNASSIGNED")
        if path.parts[0] == "plugins":
            owner = path.parts[1]
        if path.parts[0] == "sdk" or path.parts[:2] == ("src", "plugins"):
            owner = "plugin-host"
        if path.parts[:2] == ("src", "portal"):
            owner = "desktop"
        edges = set()
        for inc in re.findall(r'^#include "([^"]+)"', text, re.M):
            for target in (path.parent / inc, Path("src") / inc, Path(inc)):
                if target in texts:
                    edges.add(str(target))
                    break
        keys = []
        if path.suffix == ".qml":
            names = set(re.findall(r'\b(\w+)\b', re.sub(r'//[^\n]*', '', text)))
            keys = sorted(names.intersection(contexts))
            edges.update(str(qml[n]) for n in names.intersection(qml) if qml[n] != path)
        rows[str(path)] = dict(boundary=owner, lines=len(text.splitlines()),
                               references=sorted(edges), context_candidates=keys)
    return {"units": rows, "context_producers": contexts,
            "tests": sorted(str(p.relative_to(ROOT)) for p in (ROOT / "tests").glob("tst_*"))}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    graph = inventory()
    units = graph["units"]
    missing = [name for name, row in units.items() if row["boundary"] == "UNASSIGNED"]
    if args.json:
        print(json.dumps(graph, indent=2, sort_keys=True))
    else:
        print(f"{len(units)} source files, {len(graph['context_producers'])} context names, "
              f"{len(graph['tests'])} test sources")
        for key, count in sorted(Counter(x["boundary"] for x in units.values()).items()):
            print(f"{key:20} {count:3}")
        for name in missing:
            print("Unassigned:", name)
    if args.check and missing:
        raise SystemExit(1)
