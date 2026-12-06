#!/usr/bin/env bash
# Restore a database backup, or import the data from a Windows server folder,
# into an installed Tekken server. Safe by default: validates the source first,
# stops the service, keeps the current data in backups/pre-restore-<stamp>/ and
# rolls back if the server does not come up healthy.
#
#   sudo ./restore.sh --db /srv/backups/tekken-20261106-0415.db \
#                     --secret /srv/backups/secret-20261106-0415.key
#   sudo ./restore.sh --from /tmp/windows-export
#   sudo ./restore.sh --from /tmp/windows-export --no-start
#
# A --from directory is what you copy off the Windows server: tekken.db
# (+ tekken.db-wal if present), secret.key, patch_base/, patches/, vs_logs/.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
INSTALL_CONF="${TEKKEN_INSTALL_CONF:-$SCRIPT_DIR/install.conf}"
if [[ ! -r "$INSTALL_CONF" ]]; then
  INSTALL_CONF="${TEKKEN_INSTALL_CONF:-/etc/tekken-server/install.conf}"
fi
if [[ -r "$INSTALL_CONF" ]]; then
  # shellcheck disable=SC1091
  . "$INSTALL_CONF"
fi
: "${TEKKEN_SERVICE:=tekken-server}"
: "${TEKKEN_PREFIX:=/opt/tekken-server}"
: "${TEKKEN_DATA_DIR:=/var/lib/tekken-server}"
: "${TEKKEN_USER:=tekken}"
: "${TEKKEN_PORT:=17500}"
: "${TEKKEN_PYTHON:=python3}"

FROM=""
DB=""
SECRET=""
PATCH_BASE=""
PATCHES=""
NO_START=0
ASSUME_YES=0

log() { printf '[restore] %s\n' "$*"; }
warn() { printf '[restore] WARNING: %s\n' "$*" >&2; }
die() { printf '[restore] ERROR: %s\n' "$*" >&2; exit 1; }

usage() {
  cat <<'EOF'
Usage: restore.sh (--db FILE [--secret FILE] | --from DIR) [options]

  --db FILE          database file to restore
  --secret FILE      secret.key that belongs to that database (32 bytes).
                     If omitted the current key is kept; tokens from a backup
                     made with a different key stop working.
  --from DIR         directory with tekken.db, secret.key, patch_base/,
                     patches/ and vs_logs/ (the Windows export layout)
  --patch-base DIR   replace patch_base/ from this directory
  --patches DIR      replace patches/ from this directory
  --no-start         install the files but do not start the service
  --yes              do not ask for confirmation
  -h, --help         show this help

The current data is copied to <data>/backups/pre-restore-<stamp>/ first.
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --from) FROM="${2:?--from needs a directory}"; shift 2 ;;
    --from=*) FROM="${1#*=}"; shift ;;
    --db) DB="${2:?--db needs a file}"; shift 2 ;;
    --db=*) DB="${1#*=}"; shift ;;
    --secret) SECRET="${2:?--secret needs a file}"; shift 2 ;;
    --secret=*) SECRET="${1#*=}"; shift ;;
    --patch-base) PATCH_BASE="${2:?--patch-base needs a directory}"; shift 2 ;;
    --patch-base=*) PATCH_BASE="${1#*=}"; shift ;;
    --patches) PATCHES="${2:?--patches needs a directory}"; shift 2 ;;
    --patches=*) PATCHES="${1#*=}"; shift ;;
    --no-start) NO_START=1; shift ;;
    --yes) ASSUME_YES=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage; die "unknown option: $1" ;;
  esac
done

[[ $EUID -eq 0 ]] || die "run this as root (sudo $0 ...)"
systemctl cat "$TEKKEN_SERVICE" >/dev/null 2>&1 || die "systemd unit $TEKKEN_SERVICE not found; run install.sh first"
[[ -d "$TEKKEN_DATA_DIR" ]] || die "data directory not found: $TEKKEN_DATA_DIR"

if [[ -n "$FROM" ]]; then
  [[ -d "$FROM" ]] || die "--from directory not found: $FROM"
  DB="$FROM/tekken.db"
  if [[ -z "$SECRET" && -f "$FROM/secret.key" ]]; then
    SECRET="$FROM/secret.key"
  fi
  if [[ -z "$PATCH_BASE" && -d "$FROM/patch_base" ]]; then
    PATCH_BASE="$FROM/patch_base"
  fi
  if [[ -z "$PATCHES" && -d "$FROM/patches" ]]; then
    PATCHES="$FROM/patches"
  fi
fi

[[ -n "$DB" ]] || { usage; die "--db or --from is required"; }
[[ -f "$DB" ]] || die "database not found: $DB"
if [[ "$(readlink -f -- "$DB")" == "$(readlink -f -- "$TEKKEN_DATA_DIR/tekken.db")" ]]; then
  die "the source is the live database; restore from a backup copy, not from $DB"
fi
[[ -z "$SECRET" || -f "$SECRET" ]] || die "secret key not found: $SECRET"
if [[ -n "$SECRET" ]]; then
  SECRET_SIZE="$(wc -c < "$SECRET" | tr -d ' ')"
  [[ "$SECRET_SIZE" == "32" ]] || die "secret key must be exactly 32 bytes, got $SECRET_SIZE"
fi
if [[ -n "$PATCH_BASE" ]]; then
  [[ -d "$PATCH_BASE" ]] || die "patch_base not found: $PATCH_BASE"
  [[ -f "$PATCH_BASE/meta/_index.json" && -f "$PATCH_BASE/catalog.json" ]] \
    || die "--patch-base is not a usable game data base (needs meta/_index.json and catalog.json)"
fi
[[ -z "$PATCHES" || -d "$PATCHES" ]] || die "patches directory not found: $PATCHES"

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# Validate the source before touching anything. Copy db+wal+shm together so
# SQLite can replay the WAL exactly as the old server left it.
cp "$DB" "$TMP_DIR/tekken.db"
for suffix in -wal -shm; do
  if [[ -f "$DB$suffix" ]]; then
    cp "$DB$suffix" "$TMP_DIR/tekken.db$suffix"
  fi
done
SRC_COUNTS="$("$TEKKEN_PYTHON" - "$TMP_DIR/tekken.db" <<'PY'
import json
import sqlite3
import sys

conn = sqlite3.connect(sys.argv[1])
try:
    check = conn.execute("PRAGMA integrity_check").fetchone()[0]
    if check != "ok":
        raise SystemExit(f"integrity check failed: {check}")
    tables = {r[0] for r in conn.execute("SELECT name FROM sqlite_master WHERE type='table'")}
    missing = {"accounts", "players", "settings", "admins"} - tables
    if missing:
        raise SystemExit(f"not a Tekken database, missing tables: {sorted(missing)}")
    counts = {}
    for table in ("accounts", "admins", "fights", "vs_matches"):
        if table in tables:
            counts[table] = conn.execute(f"SELECT COUNT(*) FROM {table}").fetchone()[0]
finally:
    conn.close()
print(json.dumps(counts))
PY
)" || die "the source database is not usable; nothing was changed"

log "source: $DB $SRC_COUNTS"

if [[ $ASSUME_YES -eq 0 ]]; then
  [[ -t 0 ]] || die "no terminal for confirmation; pass --yes"
  printf 'This replaces the live database in %s. Continue? [y/N] ' "$TEKKEN_DATA_DIR"
  read -r answer
  [[ "$answer" =~ ^[Yy]$ ]] || die "aborted"
fi

STAMP="$(date -u +%Y%m%d-%H%M%S)"
BACKUP_DIR="$TEKKEN_DATA_DIR/backups/pre-restore-$STAMP"
install -d -m 0700 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$BACKUP_DIR"

was_running=0
if systemctl is-active --quiet "$TEKKEN_SERVICE"; then
  log "stopping $TEKKEN_SERVICE"
  systemctl stop "$TEKKEN_SERVICE"
  was_running=1
fi

# Keep the current database/key (and the folders we are about to replace).
if [[ -f "$TEKKEN_DATA_DIR/tekken.db" ]]; then
  "$TEKKEN_PYTHON" - "$TEKKEN_DATA_DIR/tekken.db" "$BACKUP_DIR/tekken.db" <<'PY'
import sqlite3
import sys

src = sqlite3.connect(sys.argv[1])
dst = sqlite3.connect(sys.argv[2])
try:
    src.backup(dst)
    dst.execute("PRAGMA journal_mode=DELETE")
    check = dst.execute("PRAGMA integrity_check").fetchone()[0]
finally:
    dst.close()
    src.close()
if check != "ok":
    raise SystemExit(f"could not back up the current database: {check}")
PY
  chown "$TEKKEN_USER:$(id -gn "$TEKKEN_USER")" "$BACKUP_DIR/tekken.db"
  chmod 0600 "$BACKUP_DIR/tekken.db"
fi
if [[ -f "$TEKKEN_DATA_DIR/secret.key" ]]; then
  install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" \
    "$TEKKEN_DATA_DIR/secret.key" "$BACKUP_DIR/secret.key"
fi
if [[ -d "$TEKKEN_DATA_DIR/patch_base" ]]; then
  cp -a "$TEKKEN_DATA_DIR/patch_base" "$BACKUP_DIR/patch_base"
fi
if [[ -d "$TEKKEN_DATA_DIR/patches" ]]; then
  cp -a "$TEKKEN_DATA_DIR/patches" "$BACKUP_DIR/patches"
fi
log "current data saved to $BACKUP_DIR"

rollback() {
  warn "restore failed, putting the previous data back"
  systemctl stop "$TEKKEN_SERVICE" 2>/dev/null || true
  rm -f "$TEKKEN_DATA_DIR/tekken.db" "$TEKKEN_DATA_DIR/tekken.db-wal" "$TEKKEN_DATA_DIR/tekken.db-shm"
  if [[ -f "$BACKUP_DIR/tekken.db" ]]; then
    install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$BACKUP_DIR/tekken.db" "$TEKKEN_DATA_DIR/tekken.db"
  fi
  if [[ -f "$BACKUP_DIR/secret.key" ]]; then
    install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$BACKUP_DIR/secret.key" "$TEKKEN_DATA_DIR/secret.key"
  fi
  if [[ -n "$PATCH_BASE" && -d "$BACKUP_DIR/patch_base" ]]; then
    rm -rf "$TEKKEN_DATA_DIR/patch_base"
    cp -a "$BACKUP_DIR/patch_base" "$TEKKEN_DATA_DIR/patch_base"
  fi
  if [[ -n "$PATCHES" && -d "$BACKUP_DIR/patches" ]]; then
    rm -rf "$TEKKEN_DATA_DIR/patches"
    cp -a "$BACKUP_DIR/patches" "$TEKKEN_DATA_DIR/patches"
  fi
  if [[ $was_running -eq 1 ]]; then
    systemctl start "$TEKKEN_SERVICE" 2>/dev/null || true
  fi
  die "the server did not become healthy; previous data restored from $BACKUP_DIR"
}

# Install the new database (with its WAL, if any) and replay/checkpoint it.
rm -f "$TEKKEN_DATA_DIR/tekken.db" "$TEKKEN_DATA_DIR/tekken.db-wal" "$TEKKEN_DATA_DIR/tekken.db-shm"
install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$DB" "$TEKKEN_DATA_DIR/tekken.db"
for suffix in -wal -shm; do
  if [[ -f "$DB$suffix" ]]; then
    install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$DB$suffix" "$TEKKEN_DATA_DIR/tekken.db$suffix"
  fi
done
"$TEKKEN_PYTHON" - "$TEKKEN_DATA_DIR/tekken.db" <<'PY' || rollback
import sqlite3
import sys

conn = sqlite3.connect(sys.argv[1])
try:
    conn.execute("PRAGMA wal_checkpoint(TRUNCATE)")
    conn.commit()
    check = conn.execute("PRAGMA integrity_check").fetchone()[0]
finally:
    conn.close()
if check != "ok":
    raise SystemExit(f"restored database failed its integrity check: {check}")
PY

if [[ -n "$SECRET" ]]; then
  install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$SECRET" "$TEKKEN_DATA_DIR/secret.key"
  log "secret.key restored (tokens minted with another key stop working)"
else
  warn "keeping the current secret.key; if the backup was made with a different key, players need their recovery codes"
fi

if [[ -n "$PATCH_BASE" ]]; then
  rm -rf "$TEKKEN_DATA_DIR/patch_base.new"
  cp -a "$PATCH_BASE" "$TEKKEN_DATA_DIR/patch_base.new"
  rm -rf "$TEKKEN_DATA_DIR/patch_base"
  mv "$TEKKEN_DATA_DIR/patch_base.new" "$TEKKEN_DATA_DIR/patch_base"
  log "patch_base replaced"
fi
if [[ -n "$PATCHES" ]]; then
  rm -rf "$TEKKEN_DATA_DIR/patches.new"
  cp -a "$PATCHES" "$TEKKEN_DATA_DIR/patches.new"
  rm -rf "$TEKKEN_DATA_DIR/patches"
  mv "$TEKKEN_DATA_DIR/patches.new" "$TEKKEN_DATA_DIR/patches"
  log "patches replaced"
fi
if [[ -n "$FROM" && -d "$FROM/vs_logs" ]]; then
  mkdir -p "$TEKKEN_DATA_DIR/vs_logs"
  cp -a "$FROM/vs_logs/." "$TEKKEN_DATA_DIR/vs_logs/"
  log "vs_logs copied"
fi

chown -R "$TEKKEN_USER:$(id -gn "$TEKKEN_USER")" "$TEKKEN_DATA_DIR"
chmod -R u=rwX,go= "$TEKKEN_DATA_DIR"

if [[ $NO_START -eq 1 ]]; then
  log "files installed; service not started (--no-start)"
  log "previous data kept in $BACKUP_DIR"
  exit 0
fi

log "starting $TEKKEN_SERVICE"
systemctl start "$TEKKEN_SERVICE" || rollback

health_ok() {
  "$TEKKEN_PYTHON" - "http://127.0.0.1:${TEKKEN_PORT}/v1/health" <<'PY' >/dev/null 2>&1
import json, sys, urllib.request
with urllib.request.urlopen(sys.argv[1], timeout=2) as r:
    raise SystemExit(0 if json.load(r).get("ok") is True else 1)
PY
}

deadline=$((SECONDS + 30))
until health_ok; do
  if (( SECONDS >= deadline )) || ! systemctl is-active --quiet "$TEKKEN_SERVICE"; then
    journalctl -u "$TEKKEN_SERVICE" -n 30 --no-pager >&2 || true
    rollback
  fi
  sleep 0.5
done

log "restore complete and healthy: $SRC_COUNTS"
log "previous data (database, secret, replaced folders) kept in $BACKUP_DIR"
