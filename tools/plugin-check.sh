#!/usr/bin/env bash
# M5 plugin smoke: load every installed plugin entry (panel, bar widget,
# desktop widget, layer) under the zui backend in headless umbriel sessions.
# Usage: tools/plugin-check.sh [kind or plugin-id ...]
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
base=${AILUNIA_PLUGIN_CHECK_DIR:-/tmp/opencode/ailunia-plugins}
mkdir -p "$base"

filter=("$@")
matches() {
  if [ "${#filter[@]}" -eq 0 ]; then
    return 0
  fi
  for want in "${filter[@]}"; do
    if [ "$1" = "$want" ] || [ "$2" = "$want" ]; then
      return 0
    fi
  done
  return 1
}

entries=$(python3 "$root/tools/plugin-entries.py")
count=0
ok=0
fail=0
skip=0
while IFS=$'\t' read -r kind id plugin path; do
  [ -n "$kind" ] || continue
  matches "$kind" "$plugin" || continue
  name=$(printf '%s' "$id" | tr '/:' '__')
  run=$base/run-$name
  log=$base/check-$name.log
  count=$((count + 1))

  case "$kind" in
    panel)
      envs=("AILUNIA_SURFACE=plugin-custom" "AILUNIA_PLUGIN_PANEL=$id")
      ;;
    widget)
      envs=("AILUNIA_SURFACE=plugin-bar" "AILUNIA_BAR_END=[\"$id\"]")
      ;;
    desktop_widget)
      envs=("AILUNIA_SURFACE=plugin-desktop-widget" "AILUNIA_DESKTOP_WIDGET_TYPE=$id")
      ;;
    layer)
      if [ "$id" = "noctalia/screen_recorder:overlay" ]; then
        envs=("AILUNIA_SURFACE=screen-recorder-overlay")
      else
        envs=("AILUNIA_SURFACE=plugin-layer")
      fi
      ;;
    *)
      skip=$((skip + 1))
      echo "plugin: $id SKIP (unknown kind $kind)"
      continue
      ;;
  esac

  if [ ! -d "$path" ]; then
    skip=$((skip + 1))
    echo "plugin: $id SKIP (missing $path)"
    continue
  fi

  if ! env AILUNIA_RUN_DIR="$run" AILUNIA_PLUGIN_ID="$plugin" AILUNIA_PLUGIN_PATH="$path" \
    "${envs[@]}" "$root/tools/zui-app-check.sh" >"$log" 2>&1; then
    fail=$((fail + 1))
    echo "plugin: $id FAIL (render)"
    tail -5 "$log" >&2
    continue
  fi
  if ! grep -q "zui app check: ok" "$log"; then
    fail=$((fail + 1))
    echo "plugin: $id FAIL (not ok)"
    continue
  fi
  # Check the completed capture. Strip console colors without altering the
  # evidence. An error mentioning a desktop service is still an error.
  if ! errors=$(LC_ALL=C sed -nE -e $'s/\033\\[[0-9;]*m//g' \
      -e '/\[ERR\]|script error|luau.*(error|failed)|no source path/p' "$run/noctalia.log"); then
    fail=$((fail + 1))
    echo "plugin: $id FAIL (cannot read log)"
    continue
  fi
  if [ -n "$errors" ]; then
    fail=$((fail + 1))
    echo "plugin: $id FAIL (log errors)"
    printf '%s\n' "$errors" | tail -5 >&2
    continue
  fi

  cp "$run/shot.png" "$base/$name.png"
  ok=$((ok + 1))
  if [ "$kind" = "layer" ] && [ "$id" != "noctalia/screen_recorder:overlay" ]; then
    echo "plugin: $id ok (layer is conditional; checked load only)"
  else
    echo "plugin: $id ok"
  fi
  sleep 0.5
done <<<"$entries"

echo "plugin: $ok/$count ok, $fail failed, $skip skipped"
if [ "$count" -eq 0 ]; then
  echo "plugin: no installed entries matched" >&2
  exit 1
fi
if [ "$fail" != "0" ]; then
  exit 1
fi
