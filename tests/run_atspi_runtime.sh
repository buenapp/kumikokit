#!/bin/sh
# Runs an accessibility test with its own accessibility bus and runtime
# directory, so it cannot disturb the desktop's AT-SPI socket.
launcher="$1"
shift

if [ -n "$WAYLAND_DISPLAY" ] && [ "${WAYLAND_DISPLAY#/}" = "$WAYLAND_DISPLAY" ]; then
  if [ -n "$XDG_RUNTIME_DIR" ]; then
    WAYLAND_DISPLAY="$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"
    export WAYLAND_DISPLAY
  fi
fi

private_runtime=$(mktemp -d "${TMPDIR:-/tmp}/kumikokit-atspi.XXXXXX") || exit 1
chmod 700 "$private_runtime" || exit 1
XDG_RUNTIME_DIR="$private_runtime"
export XDG_RUNTIME_DIR
unset AT_SPI_BUS_ADDRESS AT_SPI_BUS

launcher_pid=""
cleanup() {
  if [ -n "$launcher_pid" ]; then
    kill "$launcher_pid" 2>/dev/null || true
  fi
  rm -rf "$private_runtime"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

"$launcher" --launch-immediately >/dev/null 2>&1 &
launcher_pid=$!
"$@"
status=$?
exit "$status"
