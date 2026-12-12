#!/usr/bin/env bash
# Compare fixed desktop scenes. Keep historical captures separate from
# the five cases with independently verified GLES references.
# Usage: tools/golden-check.sh [--update]
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
base=${AILUNIA_GOLDEN_DIR:-/tmp/opencode/ailunia-golden}
update=0
checked=0
if [ "${1:-}" = "--update" ]; then
  update=1
fi
if [ "${AILUNIA_GOLDEN_LEGACY:-0}" = 1 ] && [ "$update" = 1 ]; then
  echo "golden: legacy comparisons are read-only" >&2
  exit 1
fi

bin=${NOCTALIA_BIN:-$root/noctalia/build-rel/ailunia}
if [ -z "${NOCTALIA_BIN:-}" ] && [ ! -x "$bin" ]; then
  bin=$root/noctalia/build-rel/noctalia
fi
if [ -z "${NOCTALIA_BIN:-}" ] && [ ! -x "$bin" ]; then
  bin=$root/noctalia/build/ailunia
fi
if [ -z "${NOCTALIA_BIN:-}" ] && [ ! -x "$bin" ]; then
  bin=$root/noctalia/build/noctalia
fi
if [ ! -x "$bin" ]; then
  echo "missing noctalia binary" >&2
  exit 1
fi

mkdir -p "$base" /tmp/opencode
lock_wallpaper=$(mktemp "$base/lock-wallpaper-XXXXXX.png")
trap 'rm -f -- "$lock_wallpaper"' EXIT
# Always refresh: a stale cached copy silently kept the pre-rebrand wallpaper in
# the lockscreen baselines (the panel matched, the blurred background did not).
cp "$root/noctalia/assets/noctalia-wallpaper.png" "$lock_wallpaper"

check() {
  local name=$1 scale=$2 lock=$3 baseline=$4 crop=$5 surface=${6:-} screen_corners=${7:-false}
  if [ -n "${AILUNIA_GOLDEN_ONLY:-}" ] && [ "$name" != "$AILUNIA_GOLDEN_ONLY" ]; then
    return 0
  fi
  checked=$((checked + 1))
  local run=$base/run-$name-$$ log=$base/check-$name.log
  local -a env_args=(
    "AILUNIA_RUN_DIR=$run"
    "AILUNIA_STATIC_BAR=1"
    "NOCTALIA_BIN=$bin"
  )
  if [ -n "$scale" ]; then
    env_args+=("AILUNIA_SCALE=$scale")
  fi
  if [ "$lock" = "1" ]; then
    env_args+=("AILUNIA_LOCK=1" "AILUNIA_LOCK_WALLPAPER=$lock_wallpaper" "AILUNIA_SECONDS=20")
    if [ "$name" = "lockscreen" ]; then
      env_args+=("AILUNIA_LOCK_TRANSITION_MS=0")
    fi
  fi
  if [ "$surface" = "lockscreen-transition" ]; then
    env_args+=(
      "AILUNIA_LOCK_WAIT=3"
      "AILUNIA_LOCK_TRANSITION_MS=4000"
      "AILUNIA_LOCK_TRANSITION_PROGRESS=0.5"
      "AILUNIA_LOCK_DISABLE_SCREENCOPY=1"
      "AILUNIA_SECONDS=8"
    )
  fi
  if [ -n "$surface" ]; then
    env_args+=("AILUNIA_SURFACE=$surface")
  fi
  if [ "$surface" = "plugin-wallpaper-mask" ]; then
    env_args+=("AILUNIA_DESKTOP_WIDGET_TYPE=local/ailunia-fixture:mask")
  fi
  if [ "$screen_corners" = "true" ]; then
    env_args+=("AILUNIA_SCREEN_CORNERS=true")
  fi

  local -a capture=("$root/tools/zui-app-check.sh")
  case "$name" in
    control-center|desktop-editor|plugin-wallpaper-mask|lockscreen|lockscreen-transition)
      if [ "${AILUNIA_GOLDEN_LEGACY:-0}" != 1 ]; then
        baseline="$root/tests/golden/gles/$name.png"
        if [ "$update" = 1 ]; then
          env_args+=("AILUNIA_RENDERER=gles")
        fi
      fi
      ;;
  esac
  case "$name" in
    launcher|control-center|clipboard|plugin-layer|plugin-desktop-widget)
      env_args+=("AILUNIA_GOLDEN_FIXTURE=1" "LC_ALL=zh_CN.UTF-8" "LANGUAGE=zh_CN")
      ;;
    desktop-editor|plugin-wallpaper-mask|lockscreen|lockscreen-transition)
      env_args+=("LC_ALL=zh_CN.UTF-8" "LANGUAGE=zh_CN")
      ;;
  esac
  case "$name" in
    control-center|clipboard|plugin-layer|plugin-desktop-widget)
      if [ "$(fc-match -f '%{family[0]}' 'Noto Sans')" != 'Noto Sans' ]; then
        echo "golden: $name needs Noto Sans (Arch package: noto-fonts)" >&2
        exit 1
      fi
      if [ "$(fc-match -f '%{family[0]}' 'Noto Sans CJK SC')" != 'Noto Sans CJK SC' ]; then
        echo "golden: $name needs Noto Sans CJK SC (Arch package: noto-fonts-cjk)" >&2
        exit 1
      fi
      ;;
  esac
  if [ "$name" = control-center ]; then
    capture=(python3 "$root/tests/fixtures/control-center/private-services.py" "${capture[@]}")
  fi
  env "${env_args[@]}" "${capture[@]}" >"$log" 2>&1 || {
    echo "golden: $name zui-app-check failed" >&2
    tail -30 "$log" >&2
    exit 1
  }
  if ! grep -q "zui app check: ok" "$log"; then
    echo "golden: $name zui-app-check did not report ok" >&2
    tail -30 "$log" >&2
    exit 1
  fi

  python3 - "$run/shot.png" "$baseline" "$update" "$crop" "$name" <<'PY'
import sys
import warnings
from pathlib import Path
try:
    from PIL import Image, ImageChops
except Exception as exc:
    print(f"golden: Pillow is required: {exc}", file=sys.stderr)
    sys.exit(2)
warnings.filterwarnings("ignore", category=DeprecationWarning)

shot_path, baseline_path, update, crop, name = sys.argv[1], Path(sys.argv[2]), sys.argv[3] == "1", sys.argv[4], sys.argv[5]
left, top, right, bottom = (int(v) for v in crop.split(","))
shot = Image.open(shot_path).convert("RGB")
if not (0 <= left < right <= shot.width and 0 <= top < bottom <= shot.height):
    sys.exit(f"golden: {name} crop {crop} outside screenshot {shot.size}")
shot = shot.crop((left, top, right, bottom))

if update:
    baseline_path.parent.mkdir(parents=True, exist_ok=True)
    shot.save(baseline_path)
    print(f"golden: {name} baseline written to {baseline_path}")
    sys.exit(0)

if not baseline_path.is_file():
    sys.exit(f"golden: missing reference {baseline_path}; use --update to create it")

baseline = Image.open(baseline_path).convert("RGB")
if baseline.size != shot.size:
    print(f"golden: {name} size mismatch shot={shot.size} baseline={baseline.size}", file=sys.stderr)
    sys.exit(1)

diff = ImageChops.difference(shot, baseline)
pixels = list(diff.getdata())
changed = sum(1 for r, g, b in pixels if max(r, g, b) > 8)
mean = sum((r + g + b) / 3 for r, g, b in pixels) / (len(pixels) * 255.0) * 100.0
changed_pct = changed / len(pixels) * 100.0
print(f"golden: {name} {shot.size[0]}x{shot.size[1]} changed={changed_pct:.2f}% mean={mean:.3f}%")
if changed_pct > 3.0 or mean > 1.0:
    print(f"golden: {name} FAIL (threshold changed<=3.00% mean<=1.000%)", file=sys.stderr)
    sys.exit(1)
PY
}

check bar "" 0 "$root/tests/golden/bar.png" "0,0,1280,60"
check bar-1.5x "1.5" 0 "$root/tests/golden/bar-1.5x.png" "0,0,1280,60"
check lockscreen "" 1 "$root/tests/golden/lockscreen.png" "0,0,1280,720"
check lockscreen-transition "" 1 "$root/tests/golden/lockscreen-transition.png" "280,120,1000,620" lockscreen-transition
check launcher "" 0 "$root/tests/golden/launcher.png" "260,50,1020,300" launcher
check control-center "" 0 "$root/tests/golden/control-center.png" "720,300,935,540" control-center
check settings "" 0 "$root/tests/golden/settings.png" "0,50,1280,720" settings
check notification "" 0 "$root/tests/golden/notification.png" "0,50,1280,200" notification
check osd "" 0 "$root/tests/golden/osd.png" "480,30,800,120" osd
check clipboard "" 0 "$root/tests/golden/clipboard.png" "270,70,1010,650" clipboard
check wallpaper "" 0 "$root/tests/golden/wallpaper.png" "150,48,1130,720" wallpaper
check session "" 0 "$root/tests/golden/session.png" "225,48,1055,185" session
check desktop-editor "" 0 "$root/tests/golden/desktop-editor.png" "0,50,1280,720" desktop-editor
check screen-corners-tl "" 0 "$root/tests/golden/screen-corners-tl.png" "0,0,64,64" screen-corners true
check screen-corners-br "" 0 "$root/tests/golden/screen-corners-br.png" "1216,656,1280,720" screen-corners true
check plugin-panel "" 0 "$root/tests/golden/plugin-panel.png" "360,50,920,450" plugin-panel
check plugin-layer "" 0 "$root/tests/golden/plugin-layer.png" "20,592,452,700" plugin-layer
check plugin-desktop-widget "" 0 "$root/tests/golden/plugin-desktop-widget.png" "440,258,842,462" plugin-desktop-widget
check plugin-wallpaper-mask "" 0 "$root/tests/golden/plugin-wallpaper-mask.png" "360,150,920,570" plugin-wallpaper-mask
check screen-recorder-overlay "" 0 "$root/tests/golden/screen-recorder-overlay.png" "260,100,1020,640" screen-recorder-overlay

if (( checked == 0 )); then
  echo "golden: unknown surface $AILUNIA_GOLDEN_ONLY" >&2
  exit 1
fi
echo "golden: ok"
