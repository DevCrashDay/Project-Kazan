#!/usr/bin/env bash
# Operator helpers for the installed Tekken server: admin accounts, bans, seasons.
#
#   sudo ./admin.sh add jin            # create an admin, or reset its password
#   sudo ./admin.sh remove jin
#   sudo ./admin.sh ban 000123
#   sudo ./admin.sh unban 000123
#   sudo ./admin.sh season-status
#
# Writing commands stop the service for a moment so the CLI and the running
# server never write the SQLite file at the same time.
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
: "${TEKKEN_PYTHON:=python3}"

usage() {
  cat <<EOF
Usage: sudo $0 <command> [args]

  add NAME                 create an admin, or reset the password of an existing one
  passwd NAME              alias for add
  remove NAME              delete an admin account and its sessions
  ban PLAYER               permanent ban by account id or player number
  unban PLAYER             lift all bans
  season-status            show the current season
  season-close-now         close the season now
  season-regrant N         re-grant season N rewards
  season-hold PLAYER_NO    hold season rewards for one player

Paths come from ${INSTALL_CONF}.
EOF
}

die() { printf 'error: %s\n' "$*" >&2; exit 1; }

[[ $EUID -eq 0 ]] || die "run this as root (sudo $0 ...)"
[[ $# -ge 1 ]] || { usage; exit 1; }

SERVER_PY="$TEKKEN_PREFIX/server.py"
[[ -f "$SERVER_PY" ]] || die "server.py not found at $SERVER_PY"

run_as_service() {
  runuser -u "$TEKKEN_USER" -- "$TEKKEN_PYTHON" "$SERVER_PY" \
    --db "$TEKKEN_DATA_DIR/tekken.db" \
    --secret "$TEKKEN_DATA_DIR/secret.key" \
    --patch-base "$TEKKEN_DATA_DIR/patch_base" \
    "$@"
}

read_password() {
  local name="$1"
  [[ -t 0 ]] || die "this command needs a terminal to read the password"
  read -rsp "New password for '${name}': " pw; echo
  read -rsp "Confirm password: " pw2; echo
  [[ "$pw" == "$pw2" ]] || die "passwords do not match"
  [[ -n "$pw" ]] || die "password cannot be empty"
}

cmd="$1"
shift || true

was_running=0
stop_for_write() {
  if systemctl is-active --quiet "$TEKKEN_SERVICE"; then
    systemctl stop "$TEKKEN_SERVICE"
    was_running=1
  fi
}
restart_after_write() {
  if [[ $was_running -eq 1 ]]; then
    systemctl start "$TEKKEN_SERVICE"
  fi
}
trap restart_after_write EXIT

case "$cmd" in
  add|passwd)
    name="${1:-}"
    [[ -n "$name" ]] || die "usage: sudo $0 add NAME"
    read_password "$name"
    stop_for_write
    printf '%s\n' "$pw" | run_as_service --add-admin "$name" --password-stdin
    ;;
  remove)
    name="${1:-}"
    [[ -n "$name" ]] || die "usage: sudo $0 remove NAME"
    stop_for_write
    run_as_service --remove-admin "$name"
    ;;
  ban)
    player="${1:-}"
    [[ -n "$player" ]] || die "usage: sudo $0 ban PLAYER"
    stop_for_write
    run_as_service --ban "$player"
    ;;
  unban)
    player="${1:-}"
    [[ -n "$player" ]] || die "usage: sudo $0 unban PLAYER"
    stop_for_write
    run_as_service --unban "$player"
    ;;
  season-status)
    run_as_service --season-status
    ;;
  season-close-now)
    stop_for_write
    run_as_service --season-close-now
    ;;
  season-regrant)
    n="${1:-}"
    [[ "$n" =~ ^[0-9]+$ ]] || die "usage: sudo $0 season-regrant N"
    stop_for_write
    run_as_service --season-regrant "$n"
    ;;
  season-hold)
    n="${1:-}"
    [[ "$n" =~ ^[0-9]+$ ]] || die "usage: sudo $0 season-hold PLAYER_NO"
    stop_for_write
    run_as_service --season-hold "$n"
    ;;
  -h|--help|help)
    usage
    ;;
  *)
    usage
    die "unknown command: $cmd"
    ;;
esac
