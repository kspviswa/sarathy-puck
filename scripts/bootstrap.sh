#!/usr/bin/env bash
# One-shot project-local dependency install (ESP-IDF, Python venv, host checks).
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT"

IDF_TAG="v5.3.2"
IDF_DIR="$REPO_ROOT/tools/esp-idf"
PYTHON311="${PYTHON311:-/opt/homebrew/opt/python@3.11/bin/python3.11}"

echo "==> Repo: $REPO_ROOT"
echo "==> IDF_TOOLS_PATH -> $REPO_ROOT/.espressif"

mkdir -p "$REPO_ROOT/tools/bin" "$REPO_ROOT/backups"
ln -sf "$PYTHON311" "$REPO_ROOT/tools/bin/python3"

if ! xcode-select -p &>/dev/null; then
  echo "ERROR: Xcode Command Line Tools missing. Run: xcode-select --install"
  exit 1
fi

need_cmd() {
  if ! command -v "$1" &>/dev/null; then
    echo "ERROR: missing '$1' on PATH (install via Homebrew: brew install cmake ninja git)"
    exit 1
  fi
}

need_cmd git
need_cmd cmake
need_cmd ninja

if [[ ! -x "$PYTHON311" ]]; then
  echo "ERROR: python@3.11 not found at $PYTHON311"
  echo "       Install: brew install python@3.11"
  exit 1
fi

if [[ ! -d "$IDF_DIR/.git" ]]; then
  echo "==> Cloning ESP-IDF $IDF_TAG (this takes a few minutes)..."
  git clone -b "$IDF_TAG" --recursive --depth 1 \
    https://github.com/espressif/esp-idf.git "$IDF_DIR"
else
  echo "==> ESP-IDF already present at $IDF_DIR"
fi

if [[ ! -d "$REPO_ROOT/.venv" ]]; then
  echo "==> Creating Python venv (.venv) with 3.11..."
  "$PYTHON311" -m venv "$REPO_ROOT/.venv"
fi

"$REPO_ROOT/.venv/bin/pip" install -U pip wheel
"$REPO_ROOT/.venv/bin/pip" install -r "$REPO_ROOT/requirements.txt"

export IDF_TOOLS_PATH="$REPO_ROOT/.espressif"
export ESP_PYTHON="$PYTHON311"
echo "==> Installing ESP-IDF tools for esp32s3 (toolchains under .espressif/)..."
(
  cd "$IDF_DIR"
  # ESP-IDF export/install must not run inside another venv.
  if [[ -n "${VIRTUAL_ENV:-}" ]]; then
    # shellcheck disable=SC1091
    deactivate 2>/dev/null || true
  fi
  ./install.sh esp32s3
)

echo ""
echo "==> Bootstrap done. Activate with:"
echo "    source $REPO_ROOT/scripts/env.sh"
echo ""
# shellcheck disable=SC1091
set +u
source "$REPO_ROOT/scripts/env.sh"
set -u
idf.py --version
"$REPO_ROOT/.venv/bin/esptool" version
"$REPO_ROOT/.venv/bin/python" -c "import websockets; print('websockets', websockets.__version__)"