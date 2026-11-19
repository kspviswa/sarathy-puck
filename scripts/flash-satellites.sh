#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# shellcheck source=scripts/env.sh
source "$ROOT/scripts/env.sh"
PORT="${ESPPORT:-/dev/cu.usbmodem1101}"
cd "$ROOT/firmware/satellites"
idf.py -p "$PORT" build flash
exec "$ROOT/scripts/monitor-satellites.sh"