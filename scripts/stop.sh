#!/usr/bin/env bash
# Stop the KESTREL engine. Pass --all (or --db) to also stop the local Postgres cluster.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PIDFILE="$ROOT/run/kestrel.pid"
STOP_DB=0

for arg in "$@"; do
  case "$arg" in
    --all|--db) STOP_DB=1 ;;
    *) echo "Usage: $0 [--all|--db]" >&2; exit 2 ;;
  esac
done

if [ -f "$PIDFILE" ]; then
  PID="$(cat "$PIDFILE")"
  if kill -0 "$PID" 2>/dev/null; then
    kill "$PID" 2>/dev/null || true
    for _ in $(seq 1 40); do
      kill -0 "$PID" 2>/dev/null || break
      sleep 0.1
    done
    kill -0 "$PID" 2>/dev/null && kill -9 "$PID" 2>/dev/null || true
  fi
  rm -f "$PIDFILE"
fi

# Catch any instance started manually (not via start.sh).
pkill -f "$ROOT/build/kestrel" 2>/dev/null || true
echo "KESTREL stopped."

if [ "$STOP_DB" -eq 1 ]; then
  export PATH="/usr/local/opt/postgresql@17/bin:/usr/local/bin:$PATH"
  export LC_ALL=C LANG=C
  PGDATA="${PGDATA:-$ROOT/.pgdata}"
  if pg_ctl -D "$PGDATA" status >/dev/null 2>&1; then
    pg_ctl -D "$PGDATA" -m fast stop >/dev/null
    echo "Postgres stopped."
  fi
fi
