#!/usr/bin/env bash
# Integration test for the org.freedesktop.FileManager1 service ("Show in
# folder"): drives the real binary over a private D-Bus session, because the
# wiring that turns a request into tabs lives in main() and the QtTest cases
# cannot reach it.
#
# Skips (exit 77) when there is no Wayland session (HyprFM refuses to start
# without one, as on CI runners) or no dbus-run-session / gdbus.
set -u

HYPRFM=${1:?usage: tst_file_manager_dbus.sh /path/to/hyprfm}

[ -n "${WAYLAND_DISPLAY:-}" ] || { echo "SKIP: no WAYLAND_DISPLAY"; exit 77; }
command -v dbus-run-session >/dev/null || { echo "SKIP: no dbus-run-session"; exit 77; }
command -v gdbus >/dev/null || { echo "SKIP: no gdbus"; exit 77; }

# Everything below runs on a bus of its own, so a file manager that is running
# for real never sees these requests and never takes part. The bus has no
# service directories: a request can never start another installed file
# manager (Nemo, Nautilus, ...) should HyprFM fail to answer it. The output
# goes through a file because services a bus activates would inherit stdout
# and can outlive the test, which would keep a pipe held by the test runner
# open.
if [ -z "${FM1_PRIVATE_BUS:-}" ]; then
    work=$(mktemp -d "${TMPDIR:-/tmp}/fm1.XXXXXXXX") || exit 1
    trap 'rm -rf "$work"' EXIT INT TERM
    conf="$work/bus.conf"
    log="$work/log"
    # An abstract Linux socket avoids both XML escaping and path length limits.
    cat > "$conf" <<XML
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:abstract=hyprfm-${work##*/}</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
XML
    FM1_PRIVATE_BUS=1 dbus-run-session --config-file="$conf" -- "$0" "$@" >"$log" 2>&1 </dev/null
    status=$?
    cat "$log"
    exit "$status"
fi

# Unix socket paths are limited to 107 bytes and HyprFM's instance socket goes
# in the runtime directory, so keep the sandbox short even when TMPDIR is not.
base=${TMPDIR:-/tmp}
if (( ${#base} > 75 )); then
    base=${XDG_RUNTIME_DIR:-/run/user/$(id -u)}
fi
SANDBOX=$(mktemp -d "$base/fm1.XXXXXX") || exit 1
PIDS=()
cleanup() {
    for pid in "${PIDS[@]:-}"; do kill "$pid" 2>/dev/null; done
    sleep 0.5
    for pid in "${PIDS[@]:-}"; do kill -9 "$pid" 2>/dev/null; done
    rm -rf "$SANDBOX"
}
trap cleanup EXIT INT TERM

REAL_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
case "${WAYLAND_DISPLAY:-}" in
    ""|/*) ;;
    *) export WAYLAND_DISPLAY="$REAL_RUNTIME_DIR/$WAYLAND_DISPLAY" ;;
esac
export XDG_RUNTIME_DIR="$SANDBOX/run"
mkdir -p -m 700 "$XDG_RUNTIME_DIR"
export TMPDIR="$SANDBOX/tmp"
mkdir -p "$TMPDIR"
export HOME="$SANDBOX/home"
export XDG_CONFIG_HOME="$HOME/.config"
export XDG_CACHE_HOME="$HOME/.cache"
export XDG_DATA_HOME="$HOME/.local/share"
mkdir -p "$HOME/.config/hyprfm"
SESSION="$HOME/.config/hyprfm/session.json"
SOCKET="$XDG_RUNTIME_DIR/hyprfm.sock"

# Folders to ask about, and a file in the first one.
SHOWN="$SANDBOX/shown folder"          # a space: the URI has to be decoded
OTHER="$SANDBOX/other"
PROPS="$SANDBOX/props"
mkdir -p "$SHOWN" "$OTHER" "$PROPS" "$SANDBOX/start"
touch "$SHOWN/the file.txt" "$PROPS/properties.txt"

failures=0
check() {
    if [ "$2" = "$3" ]; then
        echo "PASS: $1"
    else
        echo "FAIL: $1 (expected '$3', got '$2')"
        failures=$((failures + 1))
    fi
}
wait_for() {
    local deadline=$((SECONDS + $1)); shift
    while [ "$SECONDS" -lt "$deadline" ]; do
        "$@" >/dev/null 2>&1 && return 0
        sleep 0.2
    done
    return 1
}

socket_up() { [ -S "$SOCKET" ]; }
name_owner_pid() {
    local owner
    owner=$(gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
        --method org.freedesktop.DBus.GetNameOwner org.freedesktop.FileManager1 2>/dev/null \
        | sed -n "s/^('\(.*\)',)$/\1/p")
    [ -n "$owner" ] || return 1
    gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
        --method org.freedesktop.DBus.GetConnectionUnixProcessID "$owner" 2>/dev/null \
        | sed -n 's/^(uint32 \([0-9]*\),)$/\1/p'
}
name_owned_by_primary() { [ "$(name_owner_pid)" = "$primary" ]; }
in_session() { grep -qF "\"$1\"" "$SESSION" 2>/dev/null; }
alive() { kill -0 "$1" 2>/dev/null && echo yes || echo no; }
file_uri() {
    local LC_ALL=C path=$1 i ch
    printf 'file://'
    for ((i=0; i<${#path}; ++i)); do
        ch=${path:i:1}
        case "$ch" in
            [a-zA-Z0-9._~/-]) printf '%s' "$ch" ;;
            *) printf '%%%02X' "'$ch" ;;
        esac
    done
}
call() {   # method, URI ...
    local method=$1; shift
    local uris="" uri
    for uri in "$@"; do uris="${uris:+$uris, }'$uri'"; done
    timeout 10 gdbus call --session --dest org.freedesktop.FileManager1 \
        --object-path /org/freedesktop/FileManager1 \
        --method "org.freedesktop.FileManager1.$method" "[$uris]" "" >/dev/null 2>&1
}

"$HYPRFM" "$SANDBOX/start" >/dev/null 2>&1 &
primary=$!
PIDS+=("$primary")
wait_for 30 socket_up
check "HyprFM started and owns the instance socket" "$(socket_up && echo yes || echo no)" "yes"
check "the primary instance owns org.freedesktop.FileManager1" \
      "$(wait_for 10 name_owned_by_primary && echo yes || echo no)" "yes"
# Nothing below makes sense without the first two: stop instead of waiting out
# every check.
[ "$failures" -eq 0 ] || { echo "$failures check(s) failed"; exit 1; }

# --- ShowItems: the folder opens as a tab -----------------------------------
call ShowItems "$(file_uri "$SHOWN/the file.txt")"
check "ShowItems returns without an error" "$?" "0"
check "ShowItems opened the item's folder as a tab" \
      "$(wait_for 10 in_session "$SHOWN" && echo yes || echo no)" "yes"
check "HyprFM survived the request" "$(alive "$primary")" "yes"

# --- ShowFolders -------------------------------------------------------------
call ShowFolders "$(file_uri "$OTHER")"
check "ShowFolders opened the folder as a tab" \
      "$(wait_for 10 in_session "$OTHER" && echo yes || echo no)" "yes"

# --- ShowItemProperties ------------------------------------------------------
# The dialog is not visible from here. What can be seen is that the request is
# answered, that it does not open the item's folder as a tab (the dialog goes
# over what the window shows), and that HyprFM carries on.
call ShowItemProperties "$(file_uri "$PROPS/properties.txt")"
check "ShowItemProperties returns without an error" "$?" "0"
sleep 1.5
check "ShowItemProperties opened no tab" "$(in_session "$PROPS" && echo yes || echo no)" "no"
check "HyprFM survived ShowItemProperties" "$(alive "$primary")" "yes"

# --- requests that are not for a local path are ignored --------------------
call ShowFolders "smb://nowhere.invalid/share" "file://elsewhere.invalid/tmp/x"
sleep 1
check "a remote request opened nothing" "$(grep -c 'nowhere.invalid\|elsewhere.invalid' "$SESSION")" "0"
check "HyprFM survived the remote request" "$(alive "$primary")" "yes"

[ "$failures" -eq 0 ] || { echo "$failures check(s) failed"; exit 1; }
echo "all checks passed"
