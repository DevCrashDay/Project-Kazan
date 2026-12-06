#!/usr/bin/env bash
# root: install host build tooling inside WSL
set -eux
export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build pkg-config \
  unzip zip file curl wget ca-certificates \
  python3 python3-dev git
echo "APT_OK"
dpkg-query -W -f='${Package} ${Version}\n' build-essential cmake ninja-build 2>/dev/null || true
