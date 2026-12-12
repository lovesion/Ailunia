#!/usr/bin/env bash
# M1 smoke: run noctalia on the zui backend in a private headless umbriel session,
# then capture the screen. The bar must show boxes, text and icons.
set -euo pipefail
# Keep the background launcher in our group until setsid makes it the session leader.
set +m
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
bin=${NOCTALIA_BIN:-$root/noctalia/build/ailunia}
if [ -z "${NOCTALIA_BIN:-}" ] && [ ! -x "$bin" ]; then
  bin=$root/noctalia/build/noctalia
fi
run=${AILUNIA_RUN_DIR:-/tmp/opencode/ailunia-zui-app}
seconds=${AILUNIA_SECONDS:-8}
config_home=$run/config
state_home=$run/state

if [ ! -x "$bin" ]; then
  echo "missing $bin; build it first (see docs/09-m0.md)" >&2
  exit 1
fi

mkdir -p -- "$run"
if [ -L "$run" ] || [ ! -O "$run" ]; then
  echo "select an owned run directory: $run" >&2
  exit 1
fi
exec {run_lock}<"$run"
flock -n "$run_lock" || { echo "run directory is busy: $run" >&2; exit 1; }
marker=$run/.ailunia-smoke-run
if [ -e "$marker" ] || [ -L "$marker" ]; then
  if [ ! -f "$marker" ] || [ -L "$marker" ] || [ ! -O "$marker" ]; then
    echo "invalid run directory marker: $marker" >&2
    exit 1
  fi
  fusermount -u "$run/gvfs" 2>/dev/null || true
  find "$run" -mindepth 1 -maxdepth 1 -type s -name 'wayland-*' -delete
  rm -rf -- "$run"/{bin,cache,config,data,share,state,wallpapers}
  rm -f -- "$run"/{grim.log,ipc.log,lock-reply.log,noctalia.log,pre-lock.png,pre-record.png,shot.png,umbriel.log,umbriel.toml}
elif [ -n "$(find "$run" -mindepth 1 -maxdepth 1 -printf x -quit)" ]; then
  echo "run directory contains existing files; select an empty AILUNIA_RUN_DIR: $run" >&2
  exit 1
else
  touch "$marker"
fi
chmod 700 "$run"
mkdir -p "$run/wallpapers" "$config_home/noctalia/local-plugins" "$state_home"
cp "$root/noctalia/assets/noctalia-wallpaper.png" "$run/wallpapers/ailunia.png"
plugin_src="$HOME/.config/noctalia/local-plugins/liuguang"
if [ -d "$plugin_src" ]; then
  cp -a "$plugin_src" "$config_home/noctalia/local-plugins/"
fi
cp -a "$root/tests/fixtures/plugins/ailunia-fixture" "$config_home/noctalia/local-plugins/"
plugin_path=${AILUNIA_PLUGIN_PATH:-}
if [ "${AILUNIA_SURFACE:-}" = screen-recorder-overlay ] && [ -z "$plugin_path" ]; then
  plugin_path=$HOME/.local/state/noctalia/plugins/materialized/official/screen_recorder
fi
if [ -n "$plugin_path" ]; then
  if [ ! -f "$plugin_path/plugin.toml" ]; then
    echo "missing plugin manifest: $plugin_path/plugin.toml" >&2
    exit 1
  fi
  cp -a "$plugin_path" "$config_home/noctalia/local-plugins/"
fi
export XDG_RUNTIME_DIR="$run"
if [ "${AILUNIA_SURFACE:-}" = "screen-recorder-overlay" ]; then
  mkdir -p "$run/bin"
  cat >"$run/bin/slurp" <<'EOF'
#!/bin/sh
printf '640x360+320+180'
EOF
  cat >"$run/bin/gpu-screen-recorder" <<'EOF'
#!/bin/sh
tail --pid="$AILUNIA_TEST_COMPOSITOR_PID" -f /dev/null
EOF
  chmod +x "$run/bin/slurp" "$run/bin/gpu-screen-recorder"
  export PATH="$run/bin:$PATH"
fi
if [ -n "${AILUNIA_LOCK_TRANSITION_PROGRESS:-}" ]; then
  export NOCTALIA_LOCK_TRANSITION_PROGRESS="$AILUNIA_LOCK_TRANSITION_PROGRESS"
fi
if [ "${AILUNIA_LOCK_DISABLE_SCREENCOPY:-0}" = "1" ]; then
  export NOCTALIA_LOCK_DISABLE_SCREENCOPY=1
fi
printf '[general]\nshow_cheatsheet = false\n\n[output.HEADLESS-1]\nfocus_at_startup = true\n' > "$run/umbriel.toml"
if [ -n "${AILUNIA_OUTPUT_MODE:-}" ]; then
  if [[ ! $AILUNIA_OUTPUT_MODE =~ ^[1-9][0-9]*x[1-9][0-9]*@[1-9][0-9]*(\.[0-9]+)?$ ]]; then
    echo "expected AILUNIA_OUTPUT_MODE like 2560x1600@60" >&2
    exit 2
  fi
  printf 'mode = "%s"\n' "$AILUNIA_OUTPUT_MODE" >> "$run/umbriel.toml"
fi
if [ -n "${AILUNIA_SCALE:-}" ]; then
  printf 'scale = %s\n' "$AILUNIA_SCALE" >> "$run/umbriel.toml"
fi
cat > "$config_home/noctalia/config.toml" <<'EOF'
[shell]
setup_wizard_enabled = __SETUP_WIZARD__
telemetry_enabled = false
offline_mode = true
polkit_agent = false
clipboard_enabled = true

[wallpaper]
directory = "__WALLPAPER_DIR__"
enabled = true
fill_mode = "crop"

[wallpaper.default]
path = "__WALLPAPER__"

[lockscreen]
wallpaper = "__LOCK_WALLPAPER__"
blur_intensity = 0.5
tint_intensity = 0.2
transition = ["fade"]
transition_duration = __LOCK_TRANSITION_MS__

[backdrop]
enabled = __BACKDROP__
blur_intensity = 0.5
tint_intensity = 0.1

[shell.screen_corners]
enabled = __SCREEN_CORNERS__
size = 24

[plugins]
enabled = __PLUGINS_ENABLED__

[[plugins.source]]
kind = "path"
location = "__PLUGIN_SOURCE__"
name = "local"
enabled = true

[desktop_widgets]
enabled = __DESKTOP_WIDGETS_ENABLED__

[desktop_widgets.widget.fixture]
type = "__DESKTOP_WIDGET_TYPE__"
output = "HEADLESS-1"
cx = 640.0
cy = 360.0

[bar.main]
layer = "top"
position = "top"
thickness = 34
background_opacity = __BAR_OPACITY__
compositor_blur = false
radius = 12
margin_ends = 180
margin_edge = 10
padding = 14
widget_spacing = 6
shadow = false
auto_hide = false
reserve_space = true
start = ["launcher", "wallpaper"]
center = __BAR_CENTER__
end = __BAR_END__
EOF
if [ "${AILUNIA_GOLDEN_FIXTURE:-0}" = 1 ]; then
  if [ "${AILUNIA_SURFACE:-}" = launcher ]; then
    sed -i '/^\[shell\]$/a font_family = "sans-serif"' "$config_home/noctalia/config.toml"
    mkdir -p "$run/data/applications"
    # User-local Hidden entries suppress system applications while retaining
    # the desktop's Vulkan drivers, icons and other shared resources.
    for shared in /usr/local/share /usr/share /run/current-system/sw/share; do
      [ -d "$shared/applications" ] || continue
      while IFS= read -r -d '' app; do
        printf '[Desktop Entry]\nType=Application\nHidden=true\n' >"$run/data/applications/${app##*/}"
      done < <(find -L "$shared/applications" -type f -name '*.desktop' -print0)
    done
    while IFS=$'\t' read -r id name localized description icon categories; do
      printf '[Desktop Entry]\nType=Application\nName=%s\nName[zh_CN]=%s\nComment=%s\nIcon=%s\nCategories=%s\nExec=true\n' \
        "$name" "$localized" "$description" "$icon" "$categories" >"$run/data/applications/$id.desktop"
    done <"$root/tests/fixtures/launcher/applications.tsv"
  else
    sed -i '/^\[shell\]$/a font_family = "Noto Sans,Noto Sans CJK SC"' "$config_home/noctalia/config.toml"
  fi
fi
if [ -n "${AILUNIA_PANEL_TRANSPARENCY:-}" ]; then
  case "$AILUNIA_PANEL_TRANSPARENCY" in solid|soft|glass) ;; *) echo "invalid panel transparency" >&2; exit 2;; esac
  printf '\n[shell.panel]\ntransparency_mode = "%s"\n' "$AILUNIA_PANEL_TRANSPARENCY" >> "$config_home/noctalia/config.toml"
fi
if [ -n "${AILUNIA_BAR_END:-}" ]; then
  bar_center='[]'
  bar_end=$AILUNIA_BAR_END
elif [ "${AILUNIA_STATIC_BAR:-0}" = "1" ]; then
  bar_center='[]'
  bar_end='[]'
else
  bar_center='["clock"]'
  bar_end='["volume", "battery"]'
fi
plugins_enabled='["local/liuguang"]'
desktop_widgets_enabled=false
case "${AILUNIA_SURFACE:-}" in
  cpu-meter)
    plugins_enabled='[]'
    if [[ $bar_center != '["clock"]' || $bar_end != '["volume", "battery"]' ]]; then
      echo "cpu-meter requires the live clock and the normal bar" >&2
      exit 2
    fi
    ;;
  control-center-reopen)
    # Make the panel the only zui surface. Removing [bar.main] entirely
    # would let the shell create a default bar and keep its atlas alive.
    plugins_enabled='[]'
    sed -i '/^\[wallpaper\]$/,/^\[wallpaper.default\]$/s/^enabled = true$/enabled = false/
            /^\[bar.main\]$/a enabled = false' "$config_home/noctalia/config.toml"
    printf '\n[dock]\nenabled = false\n\n[hot_corners]\nenabled = false\n' >>"$config_home/noctalia/config.toml"
    ;;
  plugin-panel)
    plugins_enabled='["local/liuguang", "local/ailunia-fixture"]'
    ;;
  plugin-layer)
    if [ -n "${AILUNIA_PLUGIN_ID:-}" ]; then
      plugins_enabled="[\"$AILUNIA_PLUGIN_ID\"]"
    else
      plugins_enabled='["local/liuguang", "local/ailunia-fixture"]'
    fi
    ;;
  plugin-custom)
    if [ -n "${AILUNIA_PLUGIN_ID:-}" ]; then
      plugins_enabled="[\"$AILUNIA_PLUGIN_ID\"]"
    fi
    ;;
  screen-recorder-overlay)
    plugins_enabled='["noctalia/screen_recorder"]'
    ;;
  plugin-bar)
    if [ -n "${AILUNIA_PLUGIN_ID:-}" ]; then
      plugins_enabled="[\"$AILUNIA_PLUGIN_ID\"]"
    fi
    ;;
  plugin-desktop-widget|desktop-editor)
    if [ -n "${AILUNIA_PLUGIN_ID:-}" ]; then
      plugins_enabled="[\"$AILUNIA_PLUGIN_ID\"]"
    else
      plugins_enabled='["local/liuguang", "local/ailunia-fixture"]'
    fi
    desktop_widgets_enabled=true
    ;;
  plugin-wallpaper-mask)
    plugins_enabled='["local/liuguang", "local/ailunia-fixture"]'
    desktop_widgets_enabled=true
    AILUNIA_DESKTOP_WIDGET_TYPE=local/ailunia-fixture:mask
    ;;
esac
mask_fixture=0
if [ "${AILUNIA_DESKTOP_WIDGET_TYPE:-}" = local/ailunia-fixture:mask ] &&
   [ -z "${AILUNIA_WALLPAPER:-}" ] && [ -z "${AILUNIA_MASK_WALLPAPER:-}" ]; then
  # The mask and wallpaper must have the same source dimensions. The
  # bundled desktop wallpaper can change independently of the fixture.
  mask_fixture=1
  AILUNIA_WALLPAPER="$run/wallpapers/mask.png"
  AILUNIA_MASK_WALLPAPER=$AILUNIA_WALLPAPER
  python3 "$root/tools/check-desktop-frame.py" wallpaper \
    "$config_home/noctalia/local-plugins/ailunia-fixture/mask.png" "$AILUNIA_WALLPAPER"
fi
sed -i -e "s/__SETUP_WIZARD__/${AILUNIA_SETUP_WIZARD:-false}/" \
  -e "s|__BAR_CENTER__|$bar_center|" -e "s|__BAR_END__|$bar_end|" \
  -e "s|__WALLPAPER__|${AILUNIA_WALLPAPER:-$root/noctalia/assets/noctalia-wallpaper.png}|" \
  -e "s|__WALLPAPER_DIR__|$run/wallpapers|" \
  -e "s|__LOCK_WALLPAPER__|${AILUNIA_LOCK_WALLPAPER:-${AILUNIA_WALLPAPER:-$root/noctalia/assets/noctalia-wallpaper.png}}|" \
  -e "s/__LOCK_TRANSITION_MS__/${AILUNIA_LOCK_TRANSITION_MS:-400}/" \
  -e "s/__BACKDROP__/${AILUNIA_BACKDROP:-false}/" \
  -e "s/__SCREEN_CORNERS__/${AILUNIA_SCREEN_CORNERS:-false}/" \
  -e "s/__DESKTOP_WIDGETS_ENABLED__/$desktop_widgets_enabled/" \
  -e "s|__DESKTOP_WIDGET_TYPE__|${AILUNIA_DESKTOP_WIDGET_TYPE:-local/ailunia-fixture:widget}|" \
  -e "s|__BAR_OPACITY__|${AILUNIA_BAR_OPACITY:-1.0}|" \
  -e "s|__PLUGIN_SOURCE__|$config_home/noctalia/local-plugins|" \
  -e "s|__PLUGINS_ENABLED__|$plugins_enabled|" \
  "$config_home/noctalia/config.toml"
if [ "${AILUNIA_SURFACE:-}" = "session-countdown" ]; then
  cat >>"$config_home/noctalia/config.toml" <<'EOF'

[shell.session]
actions = [{ action = "command", command = "true", label = "Countdown", countdown_seconds = 60 }]
EOF
fi

WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=gles2 WLR_LIBINPUT_NO_DEVICES=1 LIBSEAT_BACKEND=noop \
  umbriel -c "$run/umbriel.toml" {run_lock}<&- >"$run/umbriel.log" 2>&1 &
umbriel_pid=$!
export AILUNIA_TEST_COMPOSITOR_PID=$umbriel_pid
app_pid=""

is_child_of() {
  grep -Eq "^PPid:[[:space:]]+$2$" "/proc/$1/status" 2>/dev/null
}

signal_application() {
  # $app_pid is the private dbus-run-session leader. Leave both the bus and
  # compositor up while its direct application child runs shutdown hooks.
  local children=/proc/$app_pid/task/$app_pid/children pid child=""
  local -a pids=()
  is_child_of "$app_pid" "$$" && [ -r "$children" ] || return 1
  # The Linux children file has no trailing newline.
  read -r -a pids <"$children" || :
  for pid in "${pids[@]}"; do
    [[ /proc/$pid/exe -ef $bin ]] || continue
    [ -z "$child" ] || return 1
    child=$pid
  done
  [[ -n $child ]] && is_child_of "$child" "$app_pid" && [[ /proc/$child/exe -ef $bin ]] && kill -TERM "$child"
}

wait_for_exit() {
  local deadline=$((SECONDS + 5))
  while kill -0 -- "$1" 2>/dev/null; do
    if (( SECONDS >= deadline )); then
      return 1
    fi
    sleep 0.05
  done
}

cleanup() {
  local failed=0 rc=0
  if [ -n "$app_pid" ]; then
    if ! signal_application; then
      echo "could not signal the private Ailunia child of $app_pid" >&2
      failed=1
    fi
    if ! wait_for_exit "$app_pid"; then
      echo "timed out waiting for Ailunia shutdown" >&2
      if is_child_of "$app_pid" "$$"; then
        kill -KILL -- "-$app_pid" 2>/dev/null || kill -KILL "$app_pid" 2>/dev/null || :
      fi
      failed=1
    fi
    wait "$app_pid" || rc=$?
    if (( rc != 0 )); then
      echo "Ailunia session exited with status $rc" >&2
      failed=1
    fi
    # A plugin may have left a helper in the private session's process group.
    if [ ! -e "/proc/$app_pid" ] && kill -TERM -- "-$app_pid" 2>/dev/null && ! wait_for_exit "-$app_pid"; then
      [ -e "/proc/$app_pid" ] || kill -KILL -- "-$app_pid" 2>/dev/null || :
      echo "timed out waiting for private session helpers" >&2
      failed=1
    fi
    app_pid=""
  fi
  if [ -n "$umbriel_pid" ]; then
    if ! is_child_of "$umbriel_pid" "$$" || ! kill -TERM "$umbriel_pid" 2>/dev/null; then
      echo "umbriel exited before cleanup" >&2
      failed=1
    fi
    if ! wait_for_exit "$umbriel_pid"; then
      if is_child_of "$umbriel_pid" "$$"; then
        kill -KILL "$umbriel_pid" 2>/dev/null || :
      fi
      echo "timed out waiting for umbriel shutdown" >&2
      failed=1
    fi
    rc=0
    wait "$umbriel_pid" || rc=$?
    if (( rc != 0 && rc != 143 )); then
      echo "umbriel exited with status $rc" >&2
      failed=1
    fi
    umbriel_pid=""
  fi
  fusermount -u "$run/gvfs" 2>/dev/null || true
  return "$failed"
}
trap 'cleanup || :' EXIT

display=""
for _ in $(seq 100); do
  display=$(find "$run" -maxdepth 1 -type s -name 'wayland-*' | head -1 || true)
  [ -n "$display" ] && break
  sleep 0.1
done
if [ -z "$display" ]; then
  echo "umbriel did not start" >&2
  tail -30 "$run/umbriel.log" >&2
  exit 1
fi
echo "display: $display"
if [ "${AILUNIA_SURFACE:-}" = cpu-meter ]; then
  export UMBRIEL_SOCKET="$run/umbriel-$(basename "$display").sock" XDG_CURRENT_DESKTOP=umbriel
  for _ in {1..80}; do
    [ ! -S "$UMBRIEL_SOCKET" ] || break
    kill -0 "$umbriel_pid"
    sleep 0.05
  done
  [ -S "$UMBRIEL_SOCKET" ] && [ -O "$UMBRIEL_SOCKET" ] || exit 1
fi

mkdir -p "$run/share/dbus-1/services"
cat > "$run/share/dbus-1/services/org.freedesktop.secrets.service" <<'EOF'
[D-BUS Service]
Name=org.freedesktop.secrets
Exec=/bin/false
EOF

XDG_CONFIG_HOME="$config_home" XDG_STATE_HOME="$state_home" XDG_CACHE_HOME="$run/cache" \
  XDG_DATA_HOME="$run/data" XDG_DATA_DIRS="$run/share:/usr/share:/run/current-system/sw/share" \
  WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" \
  NOCTALIA_RENDERER="${AILUNIA_RENDERER:-zui}" \
  AILUNIA_MASK_WALLPAPER="${AILUNIA_MASK_WALLPAPER:-$root/noctalia/assets/noctalia-wallpaper.png}" \
  setsid dbus-run-session -- "$bin" {run_lock}<&- \
  >"$run/noctalia.log" 2>&1 &
app_pid=$!

check_app_running() {
  # The console logger wraps ERR itself in ANSI color escapes.
  if ! kill -0 "$app_pid" 2>/dev/null || grep -Fq '] fatal:' "$run/noctalia.log"; then
    echo "Ailunia exited or reported a fatal error during capture" >&2
    tail -20 "$run/noctalia.log" >&2
    exit 1
  fi
}

sleep 4
check_app_running

send_msg() {
  XDG_CONFIG_HOME="$config_home" XDG_STATE_HOME="$state_home" XDG_CACHE_HOME="$run/cache" \
    XDG_DATA_HOME="$run/data" WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" \
    "$bin" msg "$@"
}

ipc() {
  if ! send_msg "$@" >>"$run/ipc.log" 2>&1; then
    echo "Ailunia IPC request failed: $*" >&2
    tail -5 "$run/ipc.log" >&2
    return 1
  fi
}

grab() {
  WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" grim "$1" 2>"$run/grim.log"
}

if [ "${AILUNIA_LOCK:-0}" = "1" ]; then
  grab "$run/pre-lock.png"
  send_msg session lock >"$run/lock-reply.log" || { cat "$run/lock-reply.log" >&2; exit 1; }
  sleep "${AILUNIA_LOCK_WAIT:-8}"
fi

WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" umbriel msg cheatsheet-close >/dev/null 2>&1 || true
sleep 0.5
WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" umbriel msg cheatsheet-close >/dev/null 2>&1 || true
sleep 0.5

case "${AILUNIA_SURFACE:-}" in
  launcher)
    ipc panel-open launcher
    sleep 1
    ;;
  control-center)
    ipc panel-open control-center
    sleep 3
    ;;
  control-center-audio)
    ipc panel-open control-center audio
    sleep 1
    ;;
  control-center-calendar)
    ipc panel-open control-center calendar
    sleep 2
    ;;
  control-center-system)
    ipc panel-open control-center system
    sleep 2
    ;;
  control-center-reopen)
    ipc panel-open control-center system
    sleep 2
    mkdir -p "$run/cache"
    grab "$run/cache/first.png"
    ipc panel-close control-center
    sleep 1.5
    grab "$run/cache/closed.png"
    ipc panel-open control-center system
    sleep 2
    ;;
  settings)
    ipc settings-open
    sleep 1
    ;;
  notification)
    ipc notification-show Ailunia "M3 notification"
    sleep 0.5
    ;;
  osd)
    WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" umbriel msg output-focus-next >/dev/null 2>&1 || true
    ipc osd-show volume 50
    sleep 1
    ;;
  clipboard)
    ipc clipboard-copy "Ailunia M3 clipboard"
    ipc panel-open clipboard
    sleep 1
    ;;
  wallpaper)
    ipc panel-open wallpaper
    sleep 1
    ;;
  session)
    ipc panel-open session
    sleep 1
    ;;
  session-countdown)
    ipc panel-open session command
    sleep 1
    ;;
  desktop-editor)
    sleep 2
    grab "$run/cache/before-editor.png"
    ipc desktop-widgets-edit
    sleep 1
    ;;
  screen-corners)
    sleep 0.2
    ;;
  plugin-panel)
    sleep 5
    ipc panel-open local/ailunia-fixture:panel
    sleep 2
    ;;
  plugin-custom)
    sleep 5
    ipc panel-open "${AILUNIA_PLUGIN_PANEL:?AILUNIA_PLUGIN_PANEL is required}"
    sleep 2
    ;;
  plugin-bar)
    sleep 5
    ;;
  plugin-layer)
    sleep 5
    ;;
  screen-recorder-overlay)
    sleep 3
    grab "$run/pre-record.png"
    ipc plugin noctalia/screen_recorder:service all start region
    sleep 3
    ;;
  plugin-desktop-widget)
    sleep 5
    ;;
  plugin-wallpaper-mask)
    sleep 8
    ;;
esac

lock_frame_ready() {
  grep -Fq 'session is locked' "$run/noctalia.log" || return 1
  grab "$run/shot.png" || return 1
  if [ "${AILUNIA_SURFACE:-}" = lockscreen-transition ] && [ -n "${AILUNIA_LOCK_TRANSITION_PROGRESS:-}" ]; then
    return 0
  fi
  python3 "$root/tools/check-lock-frame.py" "$run/pre-lock.png" "$run/shot.png"
}

if [ "${AILUNIA_LOCK:-0}" = 1 ]; then
  deadline=$((SECONDS + ${AILUNIA_LOCK_READY_TIMEOUT:-20}))
  until lock_frame_ready; do
    if (( SECONDS >= deadline )); then
      echo "lock frame did not become ready; see $run/noctalia.log and $run/grim.log" >&2
      exit 1
    fi
    sleep 1
  done
else
  grab "$run/shot.png"
fi
if [ "${AILUNIA_SURFACE:-}" = screen-recorder-overlay ]; then
  python3 "$root/tools/check-recorder-frame.py" "$run/pre-record.png" "$run/shot.png" "${AILUNIA_SCALE:-1}"
fi
if [ "${AILUNIA_SURFACE:-}" = control-center-reopen ]; then
  python3 "$root/tools/check-reopened-panel.py" "$run/cache/first.png" "$run/cache/closed.png" "$run/shot.png"
fi
if [ "${AILUNIA_SURFACE:-}" = desktop-editor ]; then
  ipc desktop-widgets-exit
  sleep 1
  grab "$run/cache/after-editor.png"
  python3 "$root/tools/check-desktop-frame.py" editor \
    "$run/cache/before-editor.png" "$run/shot.png" "$run/cache/after-editor.png"
fi
if [ "$mask_fixture" = 1 ]; then
  python3 "$root/tools/check-desktop-frame.py" mask "$run/shot.png"
fi

if [ "${AILUNIA_SURFACE:-}" = cpu-meter ]; then
  send_msg plugins stats >"$run/plugins.txt"
  grep -Fxq '(no plugin VMs)' "$run/plugins.txt"
  XDG_CONFIG_HOME="$config_home" XDG_STATE_HOME="$state_home" XDG_CACHE_HOME="$run/cache" \
    XDG_DATA_HOME="$run/data" WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" \
    python3 -B "$root/experiments/rendering/cpu/soft5-meter.py" --launcher "$app_pid" "$run" "$bin" \
    >"$run/actions.log"
fi

if [[ ${AILUNIA_WALLPAPER_BENCH:-0} == 1 || ${AILUNIA_WALLPAPER_BENCH:-0} == edges ]]; then
  XDG_CONFIG_HOME="$config_home" XDG_STATE_HOME="$state_home" XDG_CACHE_HOME="$run/cache" \
    XDG_DATA_HOME="$run/data" WAYLAND_DISPLAY="$(basename "$display")" XDG_RUNTIME_DIR="$run" \
    python3 "$root/tools/wallpaper-bench.py" "$bin" "$app_pid" "$root/noctalia/assets/noctalia-wallpaper.png"
fi
sleep "$seconds"
check_app_running

shutdown_failed=0
cleanup || shutdown_failed=1
trap - EXIT
if (( shutdown_failed )) || grep -Fq '] fatal:' "$run/noctalia.log"; then
  echo "Ailunia did not shut down cleanly" >&2
  tail -20 "$run/noctalia.log" >&2
  exit 1
fi

if [ "${AILUNIA_RENDERER:-zui}" = "zui" ] && ! grep -q "renderer: zui" "$run/noctalia.log"; then
  echo "zui backend was not selected" >&2
  tail -40 "$run/noctalia.log" >&2
  exit 1
fi
if [ "${AILUNIA_RENDERER:-zui}" = "gles" ] &&
   { ! grep -q "initialized EGL " "$run/noctalia.log" || grep -q "renderer: zui" "$run/noctalia.log"; }; then
  echo "GLES reference backend was not selected" >&2
  exit 1
fi
if grep -Eq 'zui: (submit|picture upload) failed' "$run/noctalia.log"; then
  echo "zui submit or picture upload failed" >&2
  grep "zui:" "$run/noctalia.log" >&2
  exit 1
fi
if [ ! -s "$run/shot.png" ]; then
  echo "no screenshot at $run/shot.png" >&2
  cat "$run/grim.log" >&2 || true
  exit 1
fi

echo "screenshot: $run/shot.png"
echo "log: $run/noctalia.log"
echo "zui app check: ok"
