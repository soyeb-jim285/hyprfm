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
        assert set(default["activationOrder"]) == expected, default
        config.parent.mkdir(exist_ok=True)
        config.write_text("[plugins]\nprofile='minimal'\n")
        assert not plan()["activationOrder"]
        for plugin in sorted(expected):
            config.write_text(f"[plugins]\nprofile='minimal'\nenabled=['{plugin}']\n")
            assert plan()["activationOrder"] == [plugin]
            config.write_text(f"[plugins]\nprofile='full'\ndisabled=['{plugin}']\n")
            assert set(plan()["activationOrder"]) == expected - {plugin}
            assert not plan("--safe-mode")["activationOrder"]
        config.write_text("[plugins]\ndisabled=[")
        assert plan()["safeMode"]
        assert config.read_text() == "[plugins]\ndisabled=["
        print(f"PASS: {len(manifests)} manifests, {len(expected)} compiled plugins")


if __name__ == "__main__":
    check(sys.argv[1], set(sys.argv[2:]))
