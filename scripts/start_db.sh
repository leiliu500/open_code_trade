#!/usr/bin/env bash
# Start (and bootstrap, if needed) the project-local PostgreSQL cluster.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PGDATA="${PGDATA:-$ROOT/.pgdata}"
PGPORT="${PGPORT:-55432}"
PGHOST="${PGHOST:-127.0.0.1}"
PGUSER="${PGUSER:-$(id -un)}"
PGDB="${PGDB:-open_code_trade}"
LOGFILE="${KESTREL_PG_LOG:-$ROOT/logs/postgres.log}"

export PATH="/usr/local/opt/postgresql@17/bin:/usr/local/bin:$PATH"
# PostgreSQL on macOS can fail multi-threaded startup without a C locale.
export LC_ALL=C LANG=C

command -v pg_ctl >/dev/null 2>&1 || { echo "pg_ctl not found (install PostgreSQL 17)" >&2; exit 1; }
command -v initdb >/dev/null 2>&1 || { echo "initdb not found (install PostgreSQL 17)" >&2; exit 1; }

mkdir -p "$ROOT/logs"

if [ ! -f "$PGDATA/PG_VERSION" ]; then
  echo "Initialising Postgres cluster at $PGDATA"
  mkdir -p "$PGDATA"
  initdb -D "$PGDATA" -U "$PGUSER" --auth=trust --encoding=UTF8 --locale=C >/dev/null
  cat >> "$PGDATA/postgresql.conf" <<EOF
listen_addresses = '$PGHOST'
port = $PGPORT
unix_socket_directories = '/tmp'
lc_messages = 'C'
lc_monetary = 'C'
lc_numeric = 'C'
lc_time = 'C'
timezone = 'UTC'
log_timezone = 'UTC'
shared_buffers = 128MB
max_connections = 50
EOF
fi

if ! pg_ctl -D "$PGDATA" status >/dev/null 2>&1; then
  echo "Starting Postgres on $PGHOST:$PGPORT"
  pg_ctl -D "$PGDATA" -l "$LOGFILE" -o "-p $PGPORT -k /tmp" start >/dev/null
fi

for _ in $(seq 1 50); do
  if pg_isready -h "$PGHOST" -p "$PGPORT" -U "$PGUSER" >/dev/null 2>&1; then break; fi
  sleep 0.2
done
pg_isready -h "$PGHOST" -p "$PGPORT" -U "$PGUSER" >/dev/null 2>&1 || {
  echo "Postgres did not become ready; see $LOGFILE" >&2; exit 1; }

if ! psql -h "$PGHOST" -p "$PGPORT" -U "$PGUSER" -d postgres -tAc \
    "SELECT 1 FROM pg_database WHERE datname='$PGDB'" | grep -q 1; then
  echo "Creating database $PGDB"
  createdb -h "$PGHOST" -p "$PGPORT" -U "$PGUSER" "$PGDB"
fi

PGOPTIONS="-c client_min_messages=warning" psql -h "$PGHOST" -p "$PGPORT" -U "$PGUSER" -d "$PGDB" -v ON_ERROR_STOP=1 \
  -f "$ROOT/sql/schema.sql" >/dev/null

echo "Postgres ready: postgresql://$PGUSER@$PGHOST:$PGPORT/$PGDB"
