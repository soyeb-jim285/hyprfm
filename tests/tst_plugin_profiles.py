"""Exercise the real binary and its embedded catalog with isolated settings."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def check(binary, expected):
    with tempfile.TemporaryDirectory(prefix="hyprfm-profiles-") as tmp:
        env = dict(os.environ, HOME=tmp, XDG_CONFIG_HOME=tmp)
        config = Path(tmp, "hyprfm/config.toml")

        def plan(*args):
            raw = subprocess.check_output([binary, "--list-plugins", *args], env=env, timeout=10)
            return json.loads(raw)

        default = plan()
        assert not config.exists()
        manifests = {json.loads(p.read_text())["id"] for p in
                     Path(__file__).resolve().parents[1].glob("plugins/*/plugin.json")}
        assert {entry["id"] for entry in default["plugins"]} == manifests
        dependencies = {p["id"]: set(p["requires"]) for p in default["plugins"]}
        def available(ids):
            return {p for p in ids if dependencies[p] <= ids}
        assert set(default["activationOrder"]) == expected, default
        config.parent.mkdir(exist_ok=True)
        config.write_text("[plugins]\nprofile='minimal'\n")
        assert not plan()["activationOrder"]
        for plugin in sorted(expected):
            config.write_text(f"[plugins]\nprofile='minimal'\nenabled=['{plugin}']\n")
            assert set(plan()["activationOrder"]) == available(({plugin} | dependencies[plugin]) & expected)
            config.write_text(f"[plugins]\nprofile='full'\ndisabled=['{plugin}']\n")
            assert set(plan()["activationOrder"]) == available(expected - {plugin})
            assert not plan("--safe-mode")["activationOrder"]
        config.write_text("[plugins]\ndisabled=[")
        assert plan()["safeMode"]
        assert config.read_text() == "[plugins]\ndisabled=["
        print(f"PASS: {len(manifests)} manifests, {len(expected)} compiled plugins")
        config.write_text("[plugins]\nprofile='full'\n")
        example = Path(__file__).resolve().parents[1] / "examples/copy-names.json"
        manifest = json.loads(example.read_text())
        plugin_id = manifest["id"]

        def manage(operation, arg, ok=True):
            result = subprocess.run([binary, "--" + operation + "-plugin", str(arg)],
                                    env=env, capture_output=True, timeout=10)
            assert (result.returncode == 0) == ok, result

        def installed():
            return next(p for p in plan()["plugins"] if p["id"] == plugin_id)

        package = Path(tmp, "plugin.json")
        for bad in ({"api": 2}, {"id": "../git"}, {"id": "git"}, {"copy": "shell"},
                    {"name": "<img>"}, {"command": "anything"}, {"name": "X" * 5000}):
            package.write_text(json.dumps({**manifest, **bad}))
            manage("install", package, False)
        package.unlink()
        package.symlink_to(example)
        manage("install", package, False)
        package.unlink()
        manage("install", example)
        manage("install", example, False)
        assert not installed()["enabled"]
        config.write_text(f"[plugins]\nprofile='minimal'\nenabled=['{plugin_id}']\n")
        assert plan()["activationOrder"] == [plugin_id]
        assert not any(p.get("community") for p in plan("--safe-mode")["plugins"])
        package.write_text(json.dumps({**manifest, "version": "1.1.0", "copy": "paths"}))
        manage("update", package)
        assert installed()["copy"] == "paths"
        assert not installed()["enabled"]
        manage("rollback", plugin_id)
        assert installed()["copy"] == "json-names"
        config.write_text(f"[plugins]\nprofile='minimal'\nenabled=['{plugin_id}']\n")
        manage("remove", plugin_id)
        assert plugin_id not in config.read_text()
        manage("install", example)
        assert not installed()["enabled"]
        manage("remove", plugin_id)
        assert not plan()["activationOrder"]
        assert not any(p.get("community") for p in plan()["plugins"])
        print("PASS: community validation, explicit opt-in, recovery, update, rollback, removal")


if __name__ == "__main__":
    check(sys.argv[1], set(sys.argv[2:]))
