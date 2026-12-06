#!/usr/bin/env bash
# Exit 0 when the server answers /v1/health with {"ok": true}, exit 1 otherwise.
# Handy for cron, Uptime Kuma, monit or a systemd timer.
#
#   ./healthcheck.sh
#   ./healthcheck.sh --url http://127.0.0.1:17500/v1/health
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
: "${TEKKEN_PORT:=17500}"
: "${TEKKEN_PYTHON:=python3}"

URL="http://127.0.0.1:${TEKKEN_PORT}/v1/health"
while [[ $# -gt 0 ]]; do
  case "$1" in
    --url) URL="${2:?--url needs a value}"; shift 2 ;;
    --url=*) URL="${1#*=}"; shift ;;
    -h|--help) echo "usage: $0 [--url URL]"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

exec "$TEKKEN_PYTHON" - "$URL" <<'PY'
import json
import sys
import urllib.error
import urllib.request

url = sys.argv[1]
try:
    with urllib.request.urlopen(url, timeout=5) as response:
        payload = json.load(response)
except (urllib.error.URLError, OSError, ValueError) as exc:
    print(f"unhealthy: {url}: {exc}")
    raise SystemExit(1)
if payload.get("ok") is not True:
    print(f"unhealthy: {url}: {payload}")
    raise SystemExit(1)
print(f"ok: {url} version={payload.get('version')}")
PY
