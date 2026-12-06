#!/usr/bin/env bash
# Build the shippable Linux release tarball from this checkout.
#
#   ./deploy/linux/build-release.sh
#   ./deploy/linux/build-release.sh --patch-base /path/to/tekken-server/patch_base
#   ./deploy/linux/build-release.sh --out /tmp/dist --version 20261106
#
# patch_base/ is game data and is not in git; point --patch-base at a copy from
# the live server (or extract it from the APK). Without it the package installs
# but the Data patches admin tab reports patch_base_missing.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd -- "$SCRIPT_DIR/../.." && pwd)"
OUT_DIR="$REPO_DIR/dist"
PATCH_BASE="${TEKKEN_PATCH_BASE:-$REPO_DIR/patch_base}"
INCLUDE_PATCH_BASE=1

log() { printf '[release] %s\n' "$*"; }
die() { printf '[release] ERROR: %s\n' "$*" >&2; exit 1; }

usage() {
  cat <<'EOF'
Usage: build-release.sh [options]

  --out DIR         output directory for the tarball (default <repo>/dist)
  --patch-base DIR  patch_base directory to include (default <repo>/patch_base)
  --no-patch-base   build a package without game data
  --version STR     version label (default: date + short git commit)
  -h, --help        show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out) OUT_DIR="${2:?--out needs a directory}"; shift 2 ;;
    --out=*) OUT_DIR="${1#*=}"; shift ;;
    --patch-base) PATCH_BASE="${2:?--patch-base needs a directory}"; shift 2 ;;
    --patch-base=*) PATCH_BASE="${1#*=}"; shift ;;
    --no-patch-base) INCLUDE_PATCH_BASE=0; shift ;;
    --version) VERSION="${2:?--version needs a value}"; shift 2 ;;
    --version=*) VERSION="${1#*=}"; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage; die "unknown option: $1" ;;
  esac
done

: "${VERSION:=}"
if [[ -z "$VERSION" ]]; then
  COMMIT="$(git -C "$REPO_DIR" rev-parse --short HEAD 2>/dev/null || echo local)"
  VERSION="$(date -u +%Y%m%d)-${COMMIT}"
fi

for f in server.py vs_ws.py patches.py bracket.py cup_time.py; do
  [[ -f "$REPO_DIR/$f" ]] || die "missing $REPO_DIR/$f"
done
for f in install.sh update.sh backup.sh restore.sh healthcheck.sh admin.sh smoke_test.py README.md tekken-server.service.in cloudflared-config.yml.example; do
  [[ -f "$SCRIPT_DIR/$f" ]] || die "missing $SCRIPT_DIR/$f"
done

# Syntax checks fail the build early instead of on the customer's server.
bash -n "$SCRIPT_DIR/install.sh"
bash -n "$SCRIPT_DIR/update.sh"
bash -n "$SCRIPT_DIR/backup.sh"
bash -n "$SCRIPT_DIR/restore.sh"
bash -n "$SCRIPT_DIR/healthcheck.sh"
bash -n "$SCRIPT_DIR/admin.sh"
"${PYTHON:-python3}" -m py_compile "$SCRIPT_DIR/smoke_test.py"

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
PKG_NAME="tekken-server-linux-${VERSION}"
PKG_DIR="$STAGE/$PKG_NAME"
mkdir -p "$PKG_DIR/deploy"

for f in server.py vs_ws.py patches.py bracket.py cup_time.py; do
  install -m 0644 "$REPO_DIR/$f" "$PKG_DIR/$f"
done
cp -a "$SCRIPT_DIR" "$PKG_DIR/deploy/linux"
find "$PKG_DIR/deploy" -name '__pycache__' -type d -prune -exec rm -rf {} +
chmod 0755 "$PKG_DIR/deploy/linux/install.sh" "$PKG_DIR/deploy/linux/update.sh" \
  "$PKG_DIR/deploy/linux/backup.sh" "$PKG_DIR/deploy/linux/restore.sh" \
  "$PKG_DIR/deploy/linux/healthcheck.sh" "$PKG_DIR/deploy/linux/admin.sh" \
  "$PKG_DIR/deploy/linux/smoke_test.py"

if [[ $INCLUDE_PATCH_BASE -eq 1 ]]; then
  if [[ -d "$PATCH_BASE/meta" && -f "$PATCH_BASE/catalog.json" && -f "$PATCH_BASE/meta/_index.json" ]]; then
    cp -a "$PATCH_BASE" "$PKG_DIR/patch_base"
    log "included patch_base from $PATCH_BASE"
  else
    die "no usable patch_base at $PATCH_BASE (need meta/_index.json and catalog.json); pass --patch-base or --no-patch-base"
  fi
else
  log "building without patch_base (--no-patch-base)"
fi

{
  echo "version=$VERSION"
  echo "built_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "git_commit=$(git -C "$REPO_DIR" rev-parse HEAD 2>/dev/null || echo unknown)"
  echo "git_branch=$(git -C "$REPO_DIR" rev-parse --abbrev-ref HEAD 2>/dev/null || echo unknown)"
  echo "patch_base_included=$INCLUDE_PATCH_BASE"
  echo "files:"
  (cd "$PKG_DIR" && find . -type f ! -name VERSION.txt -printf '%p %s\n' | sort)
} > "$PKG_DIR/VERSION.txt"

mkdir -p "$OUT_DIR"
TARBALL="$OUT_DIR/${PKG_NAME}.tar.gz"
tar -C "$STAGE" -czf "$TARBALL" "$PKG_NAME"
if command -v sha256sum >/dev/null 2>&1; then
  (cd "$OUT_DIR" && sha256sum "$(basename "$TARBALL")" > "$(basename "$TARBALL").sha256")
fi
SIZE="$(wc -c < "$TARBALL" | tr -d ' ')"
log "wrote $TARBALL (${SIZE} bytes)"
log "install with: tar -xzf $(basename "$TARBALL") && sudo ${PKG_NAME}/deploy/linux/install.sh"
