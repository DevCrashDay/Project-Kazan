#!/usr/bin/env bash
# Install the Tekken Mobile shared server on a Linux host with systemd.
#
#   sudo ./install.sh                      # install, prompt for the admin password
#   sudo ./install.sh --admin-user jin     # same, explicit admin name
#   sudo ./install.sh --no-admin           # install without an admin account
#
# Run it from an unpacked release package (the directory that contains
# server.py). See deploy/linux/README.md for the full guide.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
PACKAGE_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
if [[ ! -f "$PACKAGE_DIR/server.py" ]]; then
  # Running from the installed copy (<prefix>/deploy), not from a release.
  PACKAGE_DIR=""
fi

SERVICE="tekken-server"
SVC_USER="tekken"
PREFIX="/opt/tekken-server"
DATA_DIR="/var/lib/tekken-server"
PORT="17500"
HOST="127.0.0.1"
PYTHON=""
ADMIN_USER=""
ADMIN_PASSWORD_FILE=""
ADMIN_PASSWORD_STDIN=0
NO_ADMIN=0
NO_START=0
FORCE=0
UNINSTALL=0
PURGE=0
ASSUME_YES=0

# When this script is the installed copy (<prefix>/deploy/install.sh), adopt the
# paths that were used for the installation, so --uninstall works without args.
if [[ -r "$SCRIPT_DIR/install.conf" ]]; then
  # shellcheck disable=SC1091
  . "$SCRIPT_DIR/install.conf"
  SERVICE="${TEKKEN_SERVICE:-$SERVICE}"
  SVC_USER="${TEKKEN_USER:-$SVC_USER}"
  PREFIX="${TEKKEN_PREFIX:-$PREFIX}"
  DATA_DIR="${TEKKEN_DATA_DIR:-$DATA_DIR}"
  PORT="${TEKKEN_PORT:-$PORT}"
  HOST="${TEKKEN_HOST:-$HOST}"
  PYTHON="${TEKKEN_PYTHON:-$PYTHON}"
fi

RUNTIME_FILES="server.py vs_ws.py patches.py bracket.py cup_time.py"

usage() {
  cat <<'EOF'
Usage: install.sh [options]

Options:
  --prefix DIR              code directory (default /opt/tekken-server)
  --data-dir DIR            data directory, holds tekken.db and secret.key
                            (default /var/lib/tekken-server)
  --user NAME               system user that runs the server (default tekken)
  --service-name NAME       systemd unit name (default tekken-server)
  --port PORT               HTTP port (default 17500)
  --host ADDR               bind address (default 127.0.0.1, behind a tunnel).
                            Use 0.0.0.0 only for direct public HTTP.
  --python PATH             python3 interpreter to use (default: python3 on PATH)
  --admin-user NAME         create (or reset) this admin account
  --admin-password-file F   read the admin password from the first line of F
  --admin-password-stdin    read the admin password from stdin
  --no-admin                do not create an admin account
  --no-start                install and enable the service, but do not start it
  --force                   install over an existing installation
  --uninstall               stop and remove the service, keep data
  --purge                   with --uninstall: also delete code and data
  --yes                     do not ask before --purge
  -h, --help                show this help

The admin panel is reachable only from this machine (127.0.0.1) by design.
Use an SSH tunnel: ssh -L 8080:127.0.0.1:17500 user@server, then
open http://127.0.0.1:8080/admin.
EOF
}

log() { printf '[install] %s\n' "$*"; }
warn() { printf '[install] WARNING: %s\n' "$*" >&2; }
die() { printf '[install] ERROR: %s\n' "$*" >&2; exit 1; }

need_value() {
  [[ $# -ge 2 && -n "$2" ]] || die "$1 needs a value"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --prefix) need_value "$@"; PREFIX="$2"; shift 2 ;;
    --prefix=*) PREFIX="${1#*=}"; shift ;;
    --data-dir) need_value "$@"; DATA_DIR="$2"; shift 2 ;;
    --data-dir=*) DATA_DIR="${1#*=}"; shift ;;
    --user) need_value "$@"; SVC_USER="$2"; shift 2 ;;
    --user=*) SVC_USER="${1#*=}"; shift ;;
    --service-name) need_value "$@"; SERVICE="$2"; shift 2 ;;
    --service-name=*) SERVICE="${1#*=}"; shift ;;
    --port) need_value "$@"; PORT="$2"; shift 2 ;;
    --port=*) PORT="${1#*=}"; shift ;;
    --host) need_value "$@"; HOST="$2"; shift 2 ;;
    --host=*) HOST="${1#*=}"; shift ;;
    --python) need_value "$@"; PYTHON="$2"; shift 2 ;;
    --python=*) PYTHON="${1#*=}"; shift ;;
    --admin-user) need_value "$@"; ADMIN_USER="$2"; shift 2 ;;
    --admin-user=*) ADMIN_USER="${1#*=}"; shift ;;
    --admin-password-file) need_value "$@"; ADMIN_PASSWORD_FILE="$2"; shift 2 ;;
    --admin-password-file=*) ADMIN_PASSWORD_FILE="${1#*=}"; shift ;;
    --admin-password-stdin) ADMIN_PASSWORD_STDIN=1; shift ;;
    --no-admin) NO_ADMIN=1; shift ;;
    --no-start) NO_START=1; shift ;;
    --force) FORCE=1; shift ;;
    --uninstall) UNINSTALL=1; shift ;;
    --purge) PURGE=1; shift ;;
    --yes) ASSUME_YES=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage; die "unknown option: $1" ;;
  esac
done

[[ $EUID -eq 0 ]] || die "run this as root (sudo ./install.sh)"

UNIT_PATH="/etc/systemd/system/${SERVICE}.service"
DEFAULT_FILE="/etc/default/${SERVICE}"

validate_path() {
  local label="$1" value="$2"
  [[ "$value" = /* ]] || die "$label must be an absolute path: $value"
  [[ "$value" != "/" ]] || die "$label cannot be /"
  [[ "$value" != *[[:space:]]* ]] || die "$label must not contain whitespace: $value"
}

validate_path "--prefix" "$PREFIX"
validate_path "--data-dir" "$DATA_DIR"
[[ "$SERVICE" =~ ^[A-Za-z0-9_.@-]+$ ]] || die "invalid --service-name: $SERVICE"
[[ "$SVC_USER" =~ ^[a-z_][a-z0-9_-]*$ ]] || die "invalid --user: $SVC_USER"
[[ "$PORT" =~ ^[0-9]+$ ]] && (( PORT >= 1 && PORT <= 65535 )) || die "invalid --port: $PORT"
[[ "$HOST" =~ ^[A-Za-z0-9.:_-]+$ ]] || die "invalid --host: $HOST"

if [[ $UNINSTALL -eq 1 ]]; then
  log "stopping and removing ${SERVICE}"
  systemctl disable --now "$SERVICE" 2>/dev/null || true
  rm -f "$UNIT_PATH"
  systemctl daemon-reload
  rm -f "$DEFAULT_FILE"
  if [[ $PURGE -eq 1 ]]; then
    if [[ $ASSUME_YES -eq 0 ]]; then
      if [[ -t 0 ]]; then
        printf 'This deletes %s and %s, including all player data. Type "delete" to continue: ' "$PREFIX" "$DATA_DIR"
        read -r answer
        [[ "$answer" == "delete" ]] || die "aborted"
      else
        die "--purge without a terminal needs --yes"
      fi
    fi
    rm -rf -- "$PREFIX" "$DATA_DIR" "/etc/${SERVICE}"
    log "deleted $PREFIX, $DATA_DIR and /etc/${SERVICE}"
  else
    log "service removed; data kept in $DATA_DIR"
  fi
  exit 0
fi

if [[ -e "$PREFIX/server.py" && $FORCE -eq 0 ]]; then
  die "$PREFIX already contains an installation; use update.sh for an upgrade, or --force to reinstall"
fi

if [[ -z "$PACKAGE_DIR" ]]; then
  die "install.sh must be run from an unpacked release package (it needs server.py and deploy/linux)"
fi

if [[ -z "$PYTHON" ]]; then
  PYTHON="$(command -v python3 || true)"
fi
[[ -n "$PYTHON" ]] || die "python3 not found; install python3 (3.10 or newer) first"
"$PYTHON" - <<'PY' || die "python3 3.10 or newer is required"
import sys
raise SystemExit(0 if sys.version_info >= (3, 10) else 1)
PY
"$PYTHON" - <<'PY' || die "this python3 has no usable sqlite3/scrypt/hashlib support"
import hashlib, sqlite3  # noqa: F401
assert hasattr(hashlib, "scrypt")
PY

for f in $RUNTIME_FILES; do
  [[ -f "$PACKAGE_DIR/$f" ]] || die "release package is incomplete: $PACKAGE_DIR/$f is missing"
done
[[ -f "$SCRIPT_DIR/tekken-server.service.in" ]] || die "missing systemd unit template"

# --- service account -------------------------------------------------------
if ! id -u "$SVC_USER" >/dev/null 2>&1; then
  NOLOGIN="$(command -v nologin || command -v false)"
  useradd --system --user-group --home-dir "$DATA_DIR" --shell "$NOLOGIN" "$SVC_USER"
  log "created system user ${SVC_USER}"
fi
SVC_GROUP="$(id -gn "$SVC_USER")"

# --- code ------------------------------------------------------------------
install -d -m 0755 -o root -g root "$PREFIX"
install -d -m 0755 -o root -g root "$PREFIX/deploy"
for f in $RUNTIME_FILES; do
  install -m 0644 -o root -g root "$PACKAGE_DIR/$f" "$PREFIX/$f"
done
install -m 0644 -o root -g root "$SCRIPT_DIR/README.md" "$PREFIX/deploy/README.md"
for f in update.sh backup.sh restore.sh healthcheck.sh admin.sh smoke_test.py install.sh; do
  install -m 0755 -o root -g root "$SCRIPT_DIR/$f" "$PREFIX/deploy/$f"
done
if [[ -f "$PACKAGE_DIR/VERSION.txt" ]]; then
  install -m 0644 -o root -g root "$PACKAGE_DIR/VERSION.txt" "$PREFIX/VERSION.txt"
fi
log "installed server code in ${PREFIX}"

# --- data ------------------------------------------------------------------
install -d -m 0700 -o "$SVC_USER" -g "$SVC_GROUP" "$DATA_DIR"
for sub in backups patches vs_logs; do
  install -d -m 0700 -o "$SVC_USER" -g "$SVC_GROUP" "$DATA_DIR/$sub"
done

if [[ -d "$PACKAGE_DIR/patch_base" ]]; then
  if [[ ! -d "$DATA_DIR/patch_base" || $FORCE -eq 1 ]]; then
    rm -rf -- "$DATA_DIR/patch_base"
    cp -a "$PACKAGE_DIR/patch_base" "$DATA_DIR/patch_base"
    chown -R "$SVC_USER:$SVC_GROUP" "$DATA_DIR/patch_base"
    chmod -R u=rwX,go= "$DATA_DIR/patch_base"
    log "installed game data base (patch_base)"
  else
    log "keeping existing patch_base in ${DATA_DIR}"
  fi
else
  warn "the release package has no patch_base/; the Data patches admin tab will say patch_base_missing"
fi
log "data directory ready: ${DATA_DIR}"

# --- systemd ---------------------------------------------------------------
if [[ ! -f "$DEFAULT_FILE" ]]; then
  cat > "$DEFAULT_FILE" <<EOF
# Overrides for ${SERVICE}.service. Uncomment to change the listener.
# TEKKEN_HOST=127.0.0.1
# TEKKEN_PORT=${PORT}
EOF
  chmod 0644 "$DEFAULT_FILE"
fi

TMP_UNIT="$(mktemp)"
trap 'rm -f "$TMP_UNIT"' EXIT
sed \
  -e "s|__PREFIX__|${PREFIX}|g" \
  -e "s|__DATA_DIR__|${DATA_DIR}|g" \
  -e "s|__USER__|${SVC_USER}|g" \
  -e "s|__PORT__|${PORT}|g" \
  -e "s|__HOST__|${HOST}|g" \
  -e "s|__PYTHON__|${PYTHON}|g" \
  -e "s|__SERVICE__|${SERVICE}|g" \
  "$SCRIPT_DIR/tekken-server.service.in" > "$TMP_UNIT"
if grep -q '__[A-Z_]*__' "$TMP_UNIT"; then
  die "systemd unit template still contains placeholders"
fi
install -m 0644 -o root -g root "$TMP_UNIT" "$UNIT_PATH"
systemctl daemon-reload
systemctl enable "$SERVICE" >/dev/null
log "systemd unit installed: ${UNIT_PATH}"

# Remember where everything went so update.sh, backup.sh and admin.sh work
# even with a non-default --prefix/--data-dir.
install -d -m 0755 -o root -g root "/etc/${SERVICE}"
{
  printf '# Written by install.sh on %s. Read by the helper scripts in %s/deploy.\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$PREFIX"
  printf "TEKKEN_SERVICE='%s'\n" "$SERVICE"
  printf "TEKKEN_PREFIX='%s'\n" "$PREFIX"
  printf "TEKKEN_DATA_DIR='%s'\n" "$DATA_DIR"
  printf "TEKKEN_USER='%s'\n" "$SVC_USER"
  printf "TEKKEN_PORT='%s'\n" "$PORT"
  printf "TEKKEN_HOST='%s'\n" "$HOST"
  printf "TEKKEN_PYTHON='%s'\n" "$PYTHON"
} > "/etc/${SERVICE}/install.conf"
chmod 0644 "/etc/${SERVICE}/install.conf"
# Also keep a copy next to the helper scripts, so they work with a custom
# --service-name without knowing /etc/<service>/install.conf.
install -m 0644 -o root -g root "/etc/${SERVICE}/install.conf" "$PREFIX/deploy/install.conf"

# --- admin account ---------------------------------------------------------
if systemctl is-active --quiet "$SERVICE"; then
  systemctl stop "$SERVICE"
fi

create_admin() {
  local name="$1" pw="" pw2=""
  if [[ -n "$ADMIN_PASSWORD_FILE" ]]; then
    [[ -r "$ADMIN_PASSWORD_FILE" ]] || die "cannot read --admin-password-file"
    IFS= read -r pw < "$ADMIN_PASSWORD_FILE" || true
  elif [[ $ADMIN_PASSWORD_STDIN -eq 1 ]]; then
    IFS= read -r pw || true
  else
    [[ -t 0 ]] || die "no terminal for the admin password; use --admin-password-file, --admin-password-stdin or --no-admin"
    read -rsp "Admin password for '${name}': " pw; echo
    read -rsp "Confirm password: " pw2; echo
    [[ "$pw" == "$pw2" ]] || die "passwords do not match"
  fi
  [[ -n "$pw" ]] || die "admin password cannot be empty"
  printf '%s\n' "$pw" | runuser -u "$SVC_USER" -- "$PYTHON" "$PREFIX/server.py" \
    --db "$DATA_DIR/tekken.db" \
    --secret "$DATA_DIR/secret.key" \
    --patch-base "$DATA_DIR/patch_base" \
    --add-admin "$name" --password-stdin >/dev/null
  unset pw pw2
  log "admin account '${name}' created (re-run with --admin-user ${name} to reset the password)"
}

if [[ $NO_ADMIN -eq 0 && $FORCE -eq 1 && -z "$ADMIN_USER" && -f "$DATA_DIR/tekken.db" ]]; then
  # Reinstalling over an existing installation must not silently reset an admin
  # password. Pass --admin-user NAME to create or reset one on purpose.
  NO_ADMIN=1
  log "keeping the existing database and admin accounts (pass --admin-user NAME to reset one)"
fi

if [[ $NO_ADMIN -eq 0 ]]; then
  if [[ -z "$ADMIN_USER" ]]; then
    if [[ -t 0 ]]; then
      read -rp "Admin username [admin]: " ADMIN_USER
      ADMIN_USER="${ADMIN_USER:-admin}"
    else
      warn "no admin account created (non-interactive). Run: sudo ${PREFIX}/deploy/admin.sh add <name>"
    fi
  fi
  if [[ -n "$ADMIN_USER" ]]; then
    create_admin "$ADMIN_USER"
  fi
else
  log "no admin account changes"
fi

# --- start -----------------------------------------------------------------
health_ok() {
  "$PYTHON" - "http://127.0.0.1:${PORT}/v1/health" <<'PY' >/dev/null 2>&1
import json, sys, urllib.request
with urllib.request.urlopen(sys.argv[1], timeout=2) as r:
    raise SystemExit(0 if json.load(r).get("ok") is True else 1)
PY
}

if [[ $NO_START -eq 0 ]]; then
  systemctl restart "$SERVICE"
  for _ in $(seq 1 40); do
    if health_ok; then
      break
    fi
    if ! systemctl is-active --quiet "$SERVICE"; then
      journalctl -u "$SERVICE" -n 40 --no-pager >&2 || true
      die "the service exited during startup"
    fi
    sleep 0.5
  done
  health_ok || {
    journalctl -u "$SERVICE" -n 40 --no-pager >&2 || true
    die "the server did not answer /v1/health on port ${PORT}"
  }
  log "service started and healthy"
else
  log "service installed but not started (--no-start)"
fi

cat <<EOF

Tekken shared server is installed.

  Code    : ${PREFIX}
  Data    : ${DATA_DIR}   (tekken.db, secret.key, patch_base, backups)
  Service : systemctl status ${SERVICE}
  Logs    : journalctl -u ${SERVICE} -f
  Health  : curl -s http://127.0.0.1:${PORT}/v1/health

  Admin panel (local only by design):
    on this machine : http://127.0.0.1:${PORT}/admin
    from your PC    : ssh -L 8080:127.0.0.1:${PORT} <user>@<this-host>
                      then open http://127.0.0.1:8080/admin

  Backups : ${PREFIX}/deploy/backup.sh
  Docs    : ${PREFIX}/deploy/README.md
EOF
