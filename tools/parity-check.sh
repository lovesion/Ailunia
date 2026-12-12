#!/usr/bin/env bash
# M4 parity gate: render the same surface with the zui backend and the GLES
# reference backend in identical headless sessions, then report the pixel diff.
# Usage: tools/parity-check.sh [--gate]
#   --gate  exit 1 when any surface exceeds changed>3% or mean>1%
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
base=${AILUNIA_PARITY_DIR:-/tmp/opencode/ailunia-parity}
gate=0
checked=0
if [ "${1:-}" = "--gate" ]; then
  gate=1
fi
mkdir -p "$base"

lock_wallpaper=/tmp/opencode/ailunia-lock-wallpaper.png
# Always refresh so parity follows the wallpaper currently in the tree.
cp "$root/noctalia/assets/noctalia-wallpaper.png" "$lock_wallpaper"

check() {
  local name=$1 crop=$2 surface=${3:-} scale=${4:-}
  if [ -n "${AILUNIA_PARITY_ONLY:-}" ] && [ "$name" != "$AILUNIA_PARITY_ONLY" ]; then
    return 0
  fi
  checked=$((checked + 1))
  local -a results=()
  for renderer in zui gles; do
    local run=$base/run-$name-$renderer
    local -a args=(
      "AILUNIA_RUN_DIR=$run"
      "AILUNIA_STATIC_BAR=1"
      "AILUNIA_RENDERER=$renderer"
      "AILUNIA_LOCK_WALLPAPER=$lock_wallpaper"
    )
    if [ -n "$surface" ]; then
      args+=("AILUNIA_SURFACE=$surface")
    fi
    if [ "$surface" = "plugin-wallpaper-mask" ]; then
      args+=("AILUNIA_DESKTOP_WIDGET_TYPE=local/ailunia-fixture:mask")
    fi
    if [ "$surface" = "lockscreen-transition" ]; then
      args+=(
        "AILUNIA_LOCK=1"
        "AILUNIA_LOCK_WAIT=3"
        "AILUNIA_LOCK_TRANSITION_MS=4000"
        "AILUNIA_LOCK_TRANSITION_PROGRESS=0.0"
        "AILUNIA_LOCK_DISABLE_SCREENCOPY=1"
      )
    fi
    if [ "$name" = "lockscreen" ]; then
      args+=("AILUNIA_LOCK=1" "AILUNIA_LOCK_WAIT=8" "AILUNIA_LOCK_TRANSITION_MS=0")
    fi
    if [ "$name" = "screen-corners-tl" ] || [ "$name" = "screen-corners-br" ]; then
      args+=("AILUNIA_SCREEN_CORNERS=true")
    fi
    if [ -n "$scale" ]; then
      args+=("AILUNIA_SCALE=$scale")
    fi
    local -a capture=("$root/tools/zui-app-check.sh")
    case "$name" in
      control-center|desktop-editor|plugin-wallpaper-mask|lockscreen|lockscreen-transition)
        args+=("LC_ALL=zh_CN.UTF-8" "LANGUAGE=zh_CN")
        ;;
    esac
    if [ "$name" = control-center ]; then
      args+=("AILUNIA_GOLDEN_FIXTURE=1")
      capture=(python3 "$root/tests/fixtures/control-center/private-services.py" "${capture[@]}")
    fi
    if ! env "${args[@]}" "${capture[@]}" >"$base/check-$name-$renderer.log" 2>&1; then
      echo "parity: $name $renderer render failed" >&2
      tail -20 "$base/check-$name-$renderer.log" >&2
      exit 1
    fi
    results+=("$run/shot.png")
    sleep 0.5
  done

  python3 - "$name" "$crop" "${results[0]}" "${results[1]}" "$gate" <<'PY'
import sys
import warnings
from PIL import Image, ImageChops
warnings.filterwarnings("ignore", category=DeprecationWarning)

name, crop, zui_path, gles_path, gate = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5] == "1"
left, top, right, bottom = (int(v) for v in crop.split(","))
a = Image.open(zui_path).convert("RGB")
b = Image.open(gles_path).convert("RGB")
if a.size != b.size:
    print(f"parity: {name} size mismatch zui={a.size} gles={b.size}", file=sys.stderr)
    sys.exit(1)
if not (0 <= left < right <= a.width and 0 <= top < bottom <= a.height):
    sys.exit(f"parity: {name} crop {crop} outside screenshot {a.size}")
def compare(label, area):
    diff = ImageChops.difference(a.crop(area), b.crop(area))
    pixels = list(diff.getdata())
    changed = sum(1 for rgb in pixels if max(rgb) > 8)
    mean = sum(sum(rgb) for rgb in pixels) / (len(pixels) * 3 * 255) * 100
    changed_pct = 100.0 * changed / len(pixels)
    print(f"parity: {label} {diff.width}x{diff.height} changed={changed_pct:.2f}% mean={mean:.3f}%")
    if gate and (changed_pct > 3.0 or mean > 1.0):
        sys.exit(1)


compare(name, (left, top, right, bottom))
# Keep the narrow controls checks as well. A full-screen average alone
# can miss localized regressions in the login box or shortcut icons.
if name == "lockscreen":
    compare("lockscreen-login", (230, 520, 1050, 600))
if name == "control-center":
    compare("control-center-icons", (735, 305, 935, 360))
PY
}

check bar "0,0,1280,60"
check bar-1.5x "0,0,1280,60" "" 1.5
check launcher "260,50,1020,300" launcher
check settings "0,50,1280,720" settings
check plugin-panel "360,50,920,450" plugin-panel
check plugin-wallpaper-mask "360,150,920,570" plugin-wallpaper-mask
check lockscreen-transition "280,120,1000,620" lockscreen-transition
check screen-recorder-overlay "260,100,1020,640" screen-recorder-overlay
check lockscreen "0,0,1280,720"
check control-center "720,300,935,540" control-center
check notification "0,50,1280,200" notification
check osd "480,30,800,120" osd
check clipboard "270,70,1010,650" clipboard
check wallpaper "150,48,1130,720" wallpaper
check session "225,48,1055,185" session
check desktop-editor "0,50,1280,720" desktop-editor
check screen-corners-tl "0,0,64,64" screen-corners
check screen-corners-br "1216,656,1280,720" screen-corners
check plugin-layer "20,592,452,700" plugin-layer
check plugin-desktop-widget "440,258,842,462" plugin-desktop-widget

if (( checked == 0 )); then
  echo "parity: unknown surface $AILUNIA_PARITY_ONLY" >&2
  exit 1
fi
echo "parity: ok"
