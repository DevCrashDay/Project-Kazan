#!/usr/bin/env bash
# Update an installed Tekken server from an unpacked release package.
#
#   sudo ./update.sh --package /tmp/tekken-server-linux-20261106
#   sudo ./update.sh --package /tmp/new --with-patch-base
#
# It backs up the database and the current code first, copies the new code,
# restarts the service and checks /v1/health. If anything fails it restores the
# previous code and restarts that, so a bad release does not leave the server down.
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
: "${TEKKEN_SERVICE:=tekken-server}"
: "${TEKKEN_PREFIX:=/opt/tekken-server}"
: "${TEKKEN_DATA_DIR:=/var/lib/tekken-server}"
: "${TEKKEN_USER:=tekken}"
: "${TEKKEN_PORT:=17500}"
: "${TEKKEN_PYTHON:=python3}"

PACKAGE_DIR=""
WITH_PATCH_BASE=0
NO_BACKUP=0
NO_START=0
HEALTH_TIMEOUT=30

usage() {
  cat <<'EOF'
Usage: update.sh --package DIR [options]

  --package DIR        unpacked release directory (contains server.py)
  --with-patch-base    also copy patch_base/ from the package into the data dir
  --no-backup          skip the pre-update database/code backup (not recommended)
  --no-start           copy the code but do not restart the service
  --health-timeout N   seconds to wait for /v1/health (default 30)
  -h, --help           show this help
EOF
}

log() { printf '[update] %s\n' "$*"; }
warn() { printf '[update] WARNING: %s\n' "$*" >&2; }
die() { printf '[update] ERROR: %s\n' "$*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --package) PACKAGE_DIR="${2:?--package needs a directory}"; shift 2 ;;
    --package=*) PACKAGE_DIR="${1#*=}"; shift ;;
    --with-patch-base) WITH_PATCH_BASE=1; shift ;;
    --no-backup) NO_BACKUP=1; shift ;;
    --no-start) NO_START=1; shift ;;
    --health-timeout) HEALTH_TIMEOUT="${2:?--health-timeout needs a number}"; shift 2 ;;
    --health-timeout=*) HEALTH_TIMEOUT="${1#*=}"; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage; die "unknown option: $1" ;;
  esac
done

[[ $EUID -eq 0 ]] || die "run this as root (sudo ./update.sh ...)"
[[ -n "$PACKAGE_DIR" ]] || die "--package is required (the unpacked release directory)"
PACKAGE_DIR="$(cd -- "$PACKAGE_DIR" && pwd)"
[[ -f "$PACKAGE_DIR/server.py" ]] || die "$PACKAGE_DIR/server.py not found"
[[ -f "$TEKKEN_PREFIX/server.py" ]] || die "no installation found at $TEKKEN_PREFIX"
systemctl cat "$TEKKEN_SERVICE" >/dev/null 2>&1 || die "systemd unit $TEKKEN_SERVICE not found"

RUNTIME_FILES="server.py vs_ws.py patches.py bracket.py cup_time.py"
for f in $RUNTIME_FILES; do
  [[ -f "$PACKAGE_DIR/$f" ]] || die "release package is incomplete: $f is missing"
done

version_of() {
  sed -n 's/^VERSION = //p' "$1" 2>/dev/null | head -n 1
}
OLD_VERSION="$(version_of "$TEKKEN_PREFIX/server.py")"
NEW_VERSION="$(version_of "$PACKAGE_DIR/server.py")"

STAMP="$(date -u +%Y%m%d-%H%M%S)"
BACKUP_DIR="$TEKKEN_DATA_DIR/backups/pre-update-$STAMP"

if [[ $NO_BACKUP -eq 0 ]]; then
  install -d -m 0700 -o "$TEKKEN_USER" -g "$(id -gn "$TEKKEN_USER")" "$BACKUP_DIR"
  log "backing up database and current code to $BACKUP_DIR"
  "$TEKKEN_PYTHON" - "$TEKKEN_DATA_DIR/tekken.db" "$BACKUP_DIR/tekken.db" <<'PY'
import sqlite3
import sys

src = sqlite3.connect(sys.argv[1])
dest = sqlite3.connect(sys.argv[2])
try:
    src.backup(dest)
    dest.execute("PRAGMA journal_mode=DELETE")
    check = dest.execute("PRAGMA integrity_check").fetchone()[0]
finally:
    dest.close()
    src.close()
if check != "ok":
    raise SystemExit(f"backup integrity check failed: {check}")
PY
  chown "$TEKKEN_USER:$(id -gn "$TEKKEN_USER")" "$BACKUP_DIR/tekken.db"
  chmod 0600 "$BACKUP_DIR/tekken.db"
  tar -C "$TEKKEN_PREFIX" -czf "$BACKUP_DIR/code.tar.gz" .
  chmod 0600 "$BACKUP_DIR/code.tar.gz"
else
  warn "skipping the pre-update backup (--no-backup)"
fi

log "updating ${TEKKEN_SERVICE} ${OLD_VERSION} -> ${NEW_VERSION}"

systemctl stop "$TEKKEN_SERVICE" || true
for f in $RUNTIME_FILES; do
  install -m 0644 -o root -g root "$PACKAGE_DIR/$f" "$TEKKEN_PREFIX/$f"
done
for f in update.sh backup.sh restore.sh healthcheck.sh admin.sh smoke_test.py; do
  [[ -f "$PACKAGE_DIR/deploy/linux/$f" ]] || continue
  install -m 0755 -o root -g root "$PACKAGE_DIR/deploy/linux/$f" "$TEKKEN_PREFIX/deploy/$f"
done
if [[ -f "$PACKAGE_DIR/deploy/linux/README.md" ]]; then
  install -m 0644 -o root -g root "$PACKAGE_DIR/deploy/linux/README.md" "$TEKKEN_PREFIX/deploy/README.md"
fi
if [[ -f "$PACKAGE_DIR/VERSION.txt" ]]; then
  install -m 0644 -o root -g root "$PACKAGE_DIR/VERSION.txt" "$TEKKEN_PREFIX/VERSION.txt"
fi

if [[ $WITH_PATCH_BASE -eq 1 ]]; then
  [[ -d "$PACKAGE_DIR/patch_base" ]] || die "--with-patch-base given but the package has no patch_base/"
  rm -rf -- "$TEKKEN_DATA_DIR/patch_base.new"
  cp -a "$PACKAGE_DIR/patch_base" "$TEKKEN_DATA_DIR/patch_base.new"
  rm -rf -- "$TEKKEN_DATA_DIR/patch_base.old"
  if [[ -d "$TEKKEN_DATA_DIR/patch_base" ]]; then
    mv "$TEKKEN_DATA_DIR/patch_base" "$TEKKEN_DATA_DIR/patch_base.old"
  fi
  mv "$TEKKEN_DATA_DIR/patch_base.new" "$TEKKEN_DATA_DIR/patch_base"
  chown -R "$TEKKEN_USER:$(id -gn "$TEKKEN_USER")" "$TEKKEN_DATA_DIR/patch_base"
  chmod -R u=rwX,go= "$TEKKEN_DATA_DIR/patch_base"
  rm -rf -- "$TEKKEN_DATA_DIR/patch_base.old"
  log "replaced patch_base"
fi

health_ok() {
  "$TEKKEN_PYTHON" - "http://127.0.0.1:${TEKKEN_PORT}/v1/health" <<'PY' >/dev/null 2>&1
import json, sys, urllib.request
with urllib.request.urlopen(sys.argv[1], timeout=2) as r:
    raise SystemExit(0 if json.load(r).get("ok") is True else 1)
PY
}

rollback() {
  warn "rolling back to the previous code"
  systemctl stop "$TEKKEN_SERVICE" || true
  if [[ -f "$BACKUP_DIR/code.tar.gz" ]]; then
    tar -C "$TEKKEN_PREFIX" -xzf "$BACKUP_DIR/code.tar.gz"
  else
    warn "no code backup available, cannot roll back the files"
  fi
  systemctl start "$TEKKEN_SERVICE" || true
  die "update failed; previous code restored. Database backup: $BACKUP_DIR"
}

if [[ $NO_START -eq 1 ]]; then
  log "code copied; service not restarted (--no-start)"
  exit 0
fi

systemctl start "$TEKKEN_SERVICE"
deadline=$((SECONDS + HEALTH_TIMEOUT))
until health_ok; do
  if (( SECONDS >= deadline )); then
    journalctl -u "$TEKKEN_SERVICE" -n 40 --no-pager >&2 || true
    rollback
  fi
  if ! systemctl is-active --quiet "$TEKKEN_SERVICE"; then
    journalctl -u "$TEKKEN_SERVICE" -n 40 --no-pager >&2 || true
    rollback
  fi
  sleep 0.5
done

log "service healthy after update (${NEW_VERSION})"
if [[ $NO_BACKUP -eq 0 ]]; then
  log "pre-update backup kept in $BACKUP_DIR"
fi
