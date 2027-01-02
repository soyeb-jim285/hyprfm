"""Build, reconfigure and stage the same tree; verify the installed payload."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path(__file__).resolve().parents[1]


def run(*args):
    subprocess.run(args, cwd=source, check=True)


def exercise(build, profile, options, plugins, qml):
    run("cmake", "-S", source, "-B", build, "-G", "Ninja", "-DBUILD_TESTS=OFF",
        "-DCMAKE_BUILD_TYPE=Release", "-DHYPRFM_ENABLE_QML_CACHEGEN=ON",
        "-DHYPRFM_PROFILE=" + profile, "-DHYPRFM_TERMINAL=OFF", *options)
    run("cmake", "--build", build, "--parallel", "4")
    with tempfile.TemporaryDirectory(prefix="stage-", dir=build) as tmp:
        run("cmake", "--install", build, "--prefix", tmp)
        installed = Path(tmp)
        binary = installed / "bin/hyprfm"
        files = {f.stem for f in (installed / "share/hyprfm/HyprFM").rglob("*.qml")}
        optional = {"Sidebar", "QuickPreview", "TerminalPanel", "FileDetailedView",
                    "FileMillerView", "DetailedPane", "MillerPane", "RemoteConnectDialog",
                    "ArchivePasswordDialog", "SearchBar", "FilterPanel", "BulkRenameDialog",
                    "PreviewLoader", "CsvTable"}
        assert "FileGridView" in files and files & optional == qml, files & optional
        run(sys.executable, "tests/tst_plugin_profiles.py", binary, *plugins)
        run(sys.executable, "tests/tst_filepicker_startup.py", binary)
        print(f"{profile}: {binary.stat().st_size} bytes; staged optional QML: {sorted(qml)}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="hyprfm-profiles-") as work:
        build = Path(work)
        exercise(build, "standard", ["-DHYPRFM_SIDEBAR=OFF"],
                 ["archive", "bulk-rename", "cloud", "disk-usage", "git", "metadata",
                  "preview-pdf", "quick-preview", "remote", "search", "thumbnails",
                  "view-detailed", "view-miller", "preview-code", "preview-font", "preview-image",
                  "preview-markdown", "preview-table", "preview-text", "preview-video"],
                 {"QuickPreview", "FileDetailedView", "FileMillerView", "DetailedPane",
                  "MillerPane", "RemoteConnectDialog", "ArchivePasswordDialog",
                  "SearchBar", "FilterPanel", "BulkRenameDialog", "PreviewLoader", "CsvTable"})
        exercise(build, "minimal", ["-DHYPRFM_SIDEBAR=AUTO"], [], set())
        exercise(build, "minimal", ["-DHYPRFM_RECENTS=ON", "-DHYPRFM_PREVIEW_MARKDOWN=ON",
                  "-DHYPRFM_QUICK_PREVIEW=ON", "-DHYPRFM_THUMBNAILS=ON"],
                 ["recents", "sidebar", "preview-text", "preview-markdown", "quick-preview", "thumbnails"],
                 {"Sidebar", "QuickPreview", "PreviewLoader"})
