#!/usr/bin/env bash
# Profile the isolated session with heaptrack, then snapshot surviving allocations.
# Usage: trace.sh <variant> <build-dir> <source-tree>
#   SKIP_TOGGLES=1 skips the panel toggles (startup-only profile).
set -euo pipefail

# Resolve the sampler relative to this script before starting the session.
sampler=$(realpath -e -- "$(dirname -- "$0")/../idle-sample.py")

variant=$1
build=$2
src=$3
root=${AILUNIA_MEASURE_ROOT:-$HOME/.local/state/ailunia-measure}/$variant
export XDG_RUNTIME_DIR=$root/runtime
export XDG_CONFIG_HOME=$root/config
export XDG_STATE_HOME=$root/state
export XDG_DATA_HOME=$root/data
export XDG_CACHE_HOME=$root/cache
export NOCTALIA_LIBRARY_ASSETS_DIR=$src/noctalia/lib/assets
export NOCTALIA_APP_ASSETS_DIR=$src/noctalia/assets
export WLR_BACKENDS=headless
export WLR_HEADLESS_OUTPUTS=1
unset WAYLAND_DISPLAY

plugins=(
  0rz0rz0rz/umbriel-settings bagusk99/super-caffeine cwhirly/lunar-calendar
  local/liuguang lowcache/dropkitty nightwatch75/file-search nocode-96/cmd-runner
  noctalia/lyrics noctalia/screen_recorder noctalia/umbriel-companion
  prponkshe/umbriel-displays tordex/stdout
)

cleanup() {
  pkill -f "umbriel -c $root/config/umbriel/config.toml" 2>/dev/null || true
  pkill -f "^$build/ailunia\$" 2>/dev/null || true
  fusermount -u "$root/runtime/gvfs" 2>/dev/null || true
  pkill -f "gvfsd-fuse $root/runtime/gvfs" 2>/dev/null || true
}
trap cleanup EXIT

cat > "$root/trace-ailunia.sh" <<EOF
#!/bin/sh
exec heaptrack -o "$root/heaptrack.zst" "$build/ailunia"
EOF
chmod +x "$root/trace-ailunia.sh"
rm -f "$root/heaptrack.zst"

cd "$root"
nohup dbus-run-session -- umbriel -c "$root/config/umbriel/config.toml" -s "$root/trace-ailunia.sh" \
  >"$root/session-trace.log" 2>&1 &

for _ in $(seq 90); do
  pid=$(pgrep -u "$(id -u)" -f "^$build/ailunia\$" | head -1 || true)
  [[ -n ${pid:-} ]] && break
  sleep 1
done
[[ -n ${pid:-} ]] || { echo "ailunia did not start"; tail -20 "$root/session-trace.log"; exit 1; }
for _ in $(seq 30); do
  display=$(find "$root/runtime" -maxdepth 1 -type s -name 'wayland-*' -printf '%f\n' | head -1 || true)
  [[ -n ${display:-} ]] && break
  sleep 1
done
export WAYLAND_DISPLAY=$display
echo "pid=$pid display=$display"

for _ in $(seq 30); do
  "$build/ailunia" msg plugins list >/dev/null 2>&1 && break
  sleep 1
done
for plugin in "${plugins[@]}"; do
  "$build/ailunia" msg plugins enable "$plugin" >/dev/null || true
done
"$build/ailunia" msg config-set wallpaper.enabled true >/dev/null || true
"$build/ailunia" msg config-set wallpaper.directory "\"$root/wallpaper\"" >/dev/null || true
sleep 30
echo "stats: $("$build/ailunia" msg plugins stats 2>/dev/null | tail -1)"

for _ in 1 2 3; do
  [[ ${SKIP_TOGGLES:-0} == 1 ]] && break
  "$build/ailunia" msg panel-toggle launcher >/dev/null; sleep 3
  "$build/ailunia" msg panel-toggle control-center >/dev/null; sleep 3
  "$build/ailunia" msg panel-toggle control-center audio >/dev/null; sleep 3
done
sleep 20

python3 "$sampler" "$pid" --count 20 --anon-maps \
  >"$root/trace-window.csv" 2>"$root/trace-window.txt" || true

echo "stopping shell"
kill -TERM "$pid" 2>/dev/null || true
for _ in $(seq 60); do
  [[ -f $root/heaptrack.zst ]] && break
  sleep 1
done
sleep 3
ls -la "$root/heaptrack.zst" 2>/dev/null || echo "no heaptrack output"
