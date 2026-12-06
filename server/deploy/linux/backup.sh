#!/usr/bin/env bash
# Online backup of the Tekken server database, safe while the server runs.
#
#   sudo ./backup.sh                     # into <data>/backups, keep 14
#   sudo ./backup.sh --out /srv/copies --keep 30
#   sudo ./backup.sh --no-secret         # do not copy secret.key
#
# The server also makes its own nightly copy at 04:00. Use this script for an
# off-box cron job, for example:
#   15 4 * * * root /opt/tekken-server/deploy/backup.sh --out /srv/backups
#
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
INSTALL_CONF="${TEKKEN_INSTALL_CONF:-$SCRIPT_DIR/install.conf}"
if [[ ! -r "$INSTALL_CONF" ]]; then
  INSTALL_CONF="${TEKKEN_INSTALL_CONF:-/etc/tekken-server/install.conf}"
fi
if [[ -r "$INSTALL_CONF" ]]; then
  # shellcheck disable=SC1090
  . "$INSTALL_CONF"
fi
: "${TEKKEN_DATA_DIR:=/var/lib/tekken-server}"
: "${TEKKEN_USER:=tekken}"
: "${TEKKEN_PYTHON:=python3}"

OUT_DIR="$TEKKEN_DATA_DIR/backups"
KEEP=14
INCLUDE_SECRET=1

log() { printf '[backup] %s\n' "$*"; }
die() { printf '[backup] ERROR: %s\n' "$*" >&2; exit 1; }

usage() {
  cat <<'EOF'
Usage: backup.sh [options]

  --out DIR      write the copies there (default <data>/backups)
  --keep N       keep the newest N database copies (default 14, 0 = keep all)
  --no-secret    do not copy secret.key next to the database copy
  -h, --help     show this help

Examples:
  sudo ./backup.sh
  sudo ./backup.sh --out /srv/backups --keep 30
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out) OUT_DIR="${2:?--out needs a directory}"; shift 2 ;;
    --out=*) OUT_DIR="${1#*=}"; shift ;;
    --keep) KEEP="${2:?--keep needs a number}"; shift 2 ;;
    --keep=*) KEEP="${1#*=}"; shift ;;
    --no-secret) INCLUDE_SECRET=0; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage; die "unknown option: $1" ;;
  esac
done

[[ "$KEEP" =~ ^[0-9]+$ ]] || die "--keep must be a number"
DB="$TEKKEN_DATA_DIR/tekken.db"
[[ -f "$DB" ]] || die "database not found: $DB"
command -v "$TEKKEN_PYTHON" >/dev/null 2>&1 || die "python interpreter not found: $TEKKEN_PYTHON"

install -d -m 0700 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$OUT_DIR"
STAMP="$(date -u +%Y%m%d-%H%M%S)"
DEST="$OUT_DIR/tekken-${STAMP}.db"

"$TEKKEN_PYTHON" - "$DB" "$DEST" <<'PY'
import sqlite3
import sys

src_path, dest_path = sys.argv[1], sys.argv[2]
src = sqlite3.connect(src_path)
dest = sqlite3.connect(dest_path)
try:
    src.backup(dest)
    dest.execute("PRAGMA journal_mode=DELETE")
    ok = dest.execute("PRAGMA integrity_check").fetchone()[0]
finally:
    dest.close()
    src.close()
if ok != "ok":
    raise SystemExit(f"integrity check failed: {ok}")
PY

chmod 0600 "$DEST"
chown "$TEKKEN_USER:$(id -gn "$TEKKEN_USER")" "$DEST"

if [[ "$INCLUDE_SECRET" -eq 1 && -f "$TEKKEN_DATA_DIR/secret.key" ]]; then
  SECRET_DEST="$OUT_DIR/secret-${STAMP}.key"
  install -m 0600 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$TEKKEN_DATA_DIR/secret.key" "$SECRET_DEST"
fi

if [[ "$KEEP" -gt 0 ]]; then
  # shellcheck disable=SC2012
  ls -1t "$OUT_DIR"/tekken-*.db 2>/dev/null | tail -n "+$((KEEP + 1))" | while IFS= read -r old; do
    rm -f -- "$old" "${old%.db}.key"
  done || true
  ls -1t "$OUT_DIR"/secret-*.key 2>/dev/null | tail -n "+$((KEEP + 1))" | while IFS= read -r old; do
    rm -f -- "$old"
  done || true
fi

SIZE="$(wc -c < "$DEST" | tr -d ' ')"
log "database backed up to ${DEST} (${SIZE} bytes)"
if [[ "$INCLUDE_SECRET" -eq 1 ]]; then
  log "secret key copied next to it; restore both together or every player token stops working"
fi
