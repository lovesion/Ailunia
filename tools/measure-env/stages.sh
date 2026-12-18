#!/usr/bin/env bash
# Attribute post-panel anonymous growth stage by stage.
# Usage: stages.sh <variant> <build-dir>
set -euo pipefail

# Resolve the sampler relative to this script before starting the session.
sampler=$(realpath -e -- "$(dirname -- "$0")/../idle-sample.py")

variant=$1
build=$2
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
  pkill -f "umbriel -c $root/config/umbriel/config.toml" 2>/dev/null || true
  pkill -f "^$build/ailunia\$" 2>/dev/null || true
  fusermount -u "$root/runtime/gvfs" 2>/dev/null || true
  pkill -f "gvfsd-fuse $root/runtime/gvfs" 2>/dev/null || true
}
trap cleanup EXIT

nohup "$root/run.sh" >"$root/session-stages.log" 2>&1 &
for _ in $(seq 60); do
  pid=$(pgrep -u "$(id -u)" -f "^$build/ailunia\$" | head -1 || true)
  [[ -n ${pid:-} ]] && break
  sleep 1
done
[[ -n ${pid:-} ]] || { echo "ailunia did not start"; tail -20 "$root/session-stages.log"; exit 1; }
for _ in $(seq 30); do
  display=$(find "$root/runtime" -maxdepth 1 -type s -name 'wayland-*' -printf '%f\n' | head -1 || true)
  [[ -n ${display:-} ]] && break
  sleep 1
done
export WAYLAND_DISPLAY=$display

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

sample() { python3 "$sampler" "$pid" --count 30 --anon-maps >"$root/stage-$1.csv" 2>/dev/null; }

sample startup
for _ in 1 2 3; do "$build/ailunia" msg panel-toggle launcher >/dev/null; sleep 4; done
sleep 8; sample launcher
for _ in 1 2 3; do "$build/ailunia" msg panel-toggle control-center >/dev/null; sleep 4; done
sleep 8; sample control-center
for _ in 1 2 3; do "$build/ailunia" msg panel-toggle control-center audio >/dev/null; sleep 4; done
sleep 8; sample audio
for _ in 1 2 3; do "$build/ailunia" msg panel-toggle launcher >/dev/null; "$build/ailunia" msg panel-toggle control-center >/dev/null; sleep 4; done
sleep 30; sample settled

python3 - "$root" <<'PY'
import csv, statistics, sys
root = sys.argv[1]
print(f"{'stage':16} {'PSS':>7} {'Anon':>7} {'File':>7} {'Shmem':>6} {'Anon+Shmem':>11} {'heap':>7} {'maps':>7} {'other':>6}")
for stage in ("startup", "launcher", "control-center", "audio", "settled"):
    rows = list(csv.DictReader(open(f"{root}/stage-{stage}.csv")))
    med = lambda k: statistics.median(int(r[k]) for r in rows) / 1024
    comb = statistics.median(int(r["Pss_Anon_KiB"]) + int(r["Pss_Shmem_KiB"]) for r in rows) / 1024
    print(f"{stage:16} {med('Pss_KiB'):7.2f} {med('Pss_Anon_KiB'):7.2f} {med('Pss_File_KiB'):7.2f} "
          f"{med('Pss_Shmem_KiB'):6.2f} {comb:11.2f} {med('AnonRSS_Heap_KiB'):7.2f} "
          f"{med('AnonRSS_Maps_KiB'):7.2f} {med('AnonRSS_Other_KiB'):6.2f}")
PY

results=${AILUNIA_MEASURE_RESULTS:-$HOME/.local/state/ailunia-measure/results}
mkdir -p "$results"
stamp=$(date +%Y%m%dT%H%M%S)
for stage in startup launcher control-center audio settled; do
  cp "$root/stage-$stage.csv" "$results/$stamp-$variant-stage-$stage.csv"
done
echo "saved: $results/$stamp-$variant-stage-*"
