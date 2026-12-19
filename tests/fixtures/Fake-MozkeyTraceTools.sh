#!/bin/sh
set -eu

case "$1" in
  start)
    printf '%s\n' 'fixture ETL' > "$3"
    printf '%s\n' 'start_status=0' 'mozkey_enable=0' 'windows_tsf_enable=0' 'windows_tsf_ui_enable=0'
    ;;
  stop)
    bundle=$(dirname "$0")
    read -r uptime _ < /proc/uptime
    printf '%s\n' "$uptime" > "$bundle/etw-stop-uptime"
    if [ -f "$bundle/reject-etw-stop" ]; then
      printf '%s\n' 'control_status=5'
      exit 5
    fi
    printf '%s\n' 'control_status=0' 'events_lost=0' 'log_buffers_lost=0'
    ;;
  *)
    test "$(cat "$1")" = 'fixture ETL'
    test "$(head -n 1 "$(dirname "$1")/etw-stop.txt" | tr -d '\r')" = 'control_status=0'
    printf '%s\n' 'utc,pid,tid,source,event_id,event,details' '2026-12-05T12:00:00.000Z,99999,99999,mozkey,0,fixture,'
    ;;
esac
