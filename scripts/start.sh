#!/usr/bin/env bash
# Build if needed, start Postgres, and launch KESTREL in the background.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

mkdir -p logs run
PIDFILE="$ROOT/run/kestrel.pid"
LOGFILE="$ROOT/logs/kestrel.log"

if [ ! -f .env ]; then
  echo "Missing .env — copy .env.example to .env and fill in credentials." >&2
  exit 1
fi

"$ROOT/scripts/start_db.sh"

# Build when the binary is missing or sources are newer.
if [ ! -x build/kestrel ] || [ -n "$(find src Makefile -newer build/kestrel 2>/dev/null | head -1)" ]; then
  echo "Building KESTREL..."
  make -j4 >/dev/null
fi

if [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; then
  echo "KESTREL already running (pid $(cat "$PIDFILE"))"
else
  # Remove stale pidfile or an orphaned instance started outside the script.
  rm -f "$PIDFILE"
  if pgrep -f "$ROOT/build/kestrel" >/dev/null 2>&1; then
    echo "Stopping orphaned KESTREL process..."
    pkill -f "$ROOT/build/kestrel" || true
    sleep 1
  fi
  echo "Starting KESTREL..."
  nohup "$ROOT/build/kestrel" >>"$LOGFILE" 2>&1 &
  echo $! >"$PIDFILE"
fi

# Wait for the local dashboard to answer.
PORT="$(grep -E '^DASHBOARD_PORT=' .env 2>/dev/null | tail -1 | cut -d= -f2 | tr -d '[:space:]')"
PORT="${PORT:-8787}"
for _ in $(seq 1 60); do
  if curl -fsS "http://127.0.0.1:${PORT}/api/health" >/dev/null 2>&1; then
    echo "KESTREL is up: http://127.0.0.1:${PORT}/"
    echo "Logs: $LOGFILE"
    exit 0
  fi
  sleep 0.25
done

echo "KESTREL did not become healthy; last log lines:" >&2
tail -20 "$LOGFILE" >&2 || true
exit 1
