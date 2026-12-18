#!/usr/bin/env bash
# Run the 12-plugin idle protocol in an isolated headless session.
# Usage: measure.sh <variant> <build-dir> [--keep]
#
#   variant    env dir created by setup.sh (base, new, ...)
#   build-dir  meson build directory to run
#   --keep     leave the session running after sampling
#
# Protocol: fresh cold state -> enable the 12 public plugins + wallpaper ->
# 35 s settle -> 75 x 1 Hz startup window -> launcher/control-center(+audio)
# x3 each -> 35 s -> 75 x 1 Hz after window. Sampled with tools/idle-sample.py
# --anon-maps (that script reads smaps_rollup -> PSS/RSS/Anon/File/Shmem plus
# anonymous RSS by mapping group from smaps).
set -euo pipefail

# Resolve the sampler relative to this script before starting the session.
sampler=$(realpath -e -- "$(dirname -- "$0")/../idle-sample.py")

variant=$1
build=$2
keep=${3:-}
root=${AILUNIA_MEASURE_ROOT:-$HOME/.local/state/ailunia-measure}/$variant
export XDG_RUNTIME_DIR=$root/runtime

plugins=(
  0rz0rz0rz/umbriel-settings
  bagusk99/super-caffeine
  cwhirly/lunar-calendar
  local/liuguang
  lowcache/dropkitty
  nightwatch75/file-search
  nocode-96/cmd-runner
  noctalia/lyrics
  noctalia/screen_recorder
  noctalia/umbriel-companion
  prponkshe/umbriel-displays
  tordex/stdout
)

cleanup() {
  [[ $keep == --keep ]] && return 0
  pkill -f "umbriel -c $root/config/umbriel/config.toml" 2>/dev/null || true
  pkill -f "^$build/ailunia\$" 2>/dev/null || true
  # The shell's gvfs daemon keeps a FUSE mount inside the isolated runtime dir.
  fusermount -u "$root/runtime/gvfs" 2>/dev/null || true
  pkill -f "gvfsd-fuse $root/runtime/gvfs" 2>/dev/null || true
}
trap cleanup EXIT

nohup "$root/run.sh" >"$root/session.log" 2>&1 &
for _ in $(seq 60); do
  pid=$(pgrep -u "$(id -u)" -f "^$build/ailunia\$" | head -1 || true)
  [[ -n ${pid:-} ]] && break
  sleep 1
done
[[ -n ${pid:-} ]] || { echo "ailunia did not start"; tail -20 "$root/session.log"; exit 1; }
echo "pid=$pid"

for _ in $(seq 30); do
  display=$(find "$root/runtime" -maxdepth 1 -type s -name 'wayland-*' -printf '%f\n' | head -1 || true)
  [[ -n ${display:-} ]] && break
  sleep 1
done
[[ -n ${display:-} ]] || { echo "no wayland socket"; exit 1; }
export WAYLAND_DISPLAY=$display
echo "display=$display"

for _ in $(seq 30); do
  "$build/ailunia" msg plugins list >/dev/null 2>&1 && break
  sleep 1
done
for plugin in "${plugins[@]}"; do
  "$build/ailunia" msg plugins enable "$plugin" >/dev/null || echo "enable failed: $plugin"
done
"$build/ailunia" msg config-set wallpaper.enabled true >/dev/null || echo "wallpaper enable failed"
"$build/ailunia" msg config-set wallpaper.directory "\"$root/wallpaper\"" >/dev/null || echo "wallpaper not set"
sleep 3
for _ in $(seq 60); do
  stats=$("$build/ailunia" msg plugins stats 2>/dev/null | tail -1 || true)
  [[ $stats == total* ]] && break
  sleep 1
done
echo "stats: ${stats:-none}"
"$build/ailunia" msg plugins stats >"$root/plugins.txt" 2>&1 || true
"$build/ailunia" --version >"$root/version.txt" 2>&1 || true

sleep 35
python3 "$sampler" "$pid" --count 75 --anon-maps \
  >"$root/startup.csv" 2>"$root/startup-summary.txt"

for _ in 1 2 3; do
  "$build/ailunia" msg panel-toggle launcher >/dev/null
  sleep 3
  "$build/ailunia" msg panel-toggle control-center >/dev/null
  sleep 3
  "$build/ailunia" msg panel-toggle control-center audio >/dev/null
  sleep 3
done
sleep 35
python3 "$sampler" "$pid" --count 75 --anon-maps \
  >"$root/after.csv" 2>"$root/after-summary.txt"

grim "$root/shot.png" 2>/dev/null || true
results=${AILUNIA_MEASURE_RESULTS:-$HOME/.local/state/ailunia-measure/results}
mkdir -p "$results"
stamp=$(date +%Y%m%dT%H%M%S)
cp "$root/startup.csv" "$results/$stamp-$variant-startup.csv"
cp "$root/after.csv" "$results/$stamp-$variant-after.csv"
cp "$root/shot.png" "$results/$stamp-$variant-shot.png" 2>/dev/null || true
cp "$root/plugins.txt" "$results/$stamp-$variant-plugins.txt" 2>/dev/null || true
echo "saved: $results/$stamp-$variant-*"
echo "startup: $(cat "$root/startup-summary.txt")"
echo "after:   $(cat "$root/after-summary.txt")"