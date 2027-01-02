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
        directory = config.parent / "community"
        for i in range(32):
            name = f"community-test-{i}"
            (directory / (name + ".json")).write_text(json.dumps({**manifest, "id": name}))
        assert sum(bool(p.get("community")) for p in plan()["plugins"]) == 32
        manage("install", example, False)
        (directory / "community-test-0.json").write_text("{")
        assert any("community-test-0.json" in warning for warning in plan()["warnings"])
        manage("remove", "community-test-0")
        for path in directory.glob("community-test-*.json"):
            path.unlink()
        print("PASS: community validation, explicit opt-in, recovery, update, rollback, removal")
        formatter = example.with_name("format-names.json")
        request = json.dumps({"api": 1, "names": ["abc.txt"] * 20,
                              "format": r"names => names.map(n => n.replace(/\.txt$/, '')).join(',')"})
        worker = subprocess.run([binary, "--formatter-worker"], input=request, text=True,
                                env=env, capture_output=True, timeout=5)
        plugin_id = json.loads(formatter.read_text())["id"]
        manage("install", formatter)
        config.write_text(f"[plugins]\nenabled=['{plugin_id}']\n")
        assert not installed()["enabled"]
        if installed()["reason"] == "not built":
            assert worker.returncode == 77 and not worker.stdout, worker
            with config.open("a") as f:
                f.write(f"[plugins.approved]\n{plugin_id}='{installed()['digest']}'\n")
            assert not installed()["enabled"] and installed()["reason"] == "not built"
            print("PASS: worker support absent, executable contributions blocked")
            return
        assert installed()["reason"] == "approval required"
        assert worker.returncode == 0, worker
        assert json.loads(worker.stdout) == {"api": 1, "text": ",".join(["abc"] * 20)}
        digest = installed()["digest"]
        with config.open("a") as f:
            f.write(f"[plugins.approved]\n{plugin_id}='{digest}'\n")
        assert installed()["enabled"]
        entry = config.parent / "community" / (plugin_id + ".json")
        entry.write_text(json.dumps({**json.loads(entry.read_text()), "format": "names => 'changed'"}))
        assert not installed()["enabled"]
        manage("remove", plugin_id)
        assert plugin_id not in config.read_text()
        print("PASS: formatter approval is bound to manifest contents")


if __name__ == "__main__":
    check(sys.argv[1], set(sys.argv[2:]))
