# Project-local ESP-IDF + Python tooling. Source from repo root:
#   source scripts/env.sh
#
# Does not modify ~/.zshrc or install under ~ besides what you export here.

_REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")/.." && pwd)"

export WAVESHARE_ESP32_ROOT="$_REPO_ROOT"
export IDF_TOOLS_PATH="$_REPO_ROOT/.espressif"
export IDF_PATH="$_REPO_ROOT/tools/esp-idf"
# ESP-IDF export.sh refuses to run inside an active venv.
if [[ -n "${VIRTUAL_ENV:-}" ]] && [[ "${VIRTUAL_ENV}" != "$_REPO_ROOT/.espressif/"* ]]; then
  # shellcheck disable=SC1091
  deactivate 2>/dev/null || true
fi

# tools/bin/python3 -> python3.11 so detect_python.sh does not pick macOS 3.9.
export PATH="$_REPO_ROOT/tools/bin:${PATH:-}"

if [[ -f "$IDF_PATH/export.sh" ]]; then
  # shellcheck disable=SC1091
  source "$IDF_PATH/export.sh"
else
  echo "WARN: ESP-IDF not installed yet at $IDF_PATH (run scripts/bootstrap.sh)" >&2
fi

# Mock/sim Python packages; keep IDF's python_env ahead of this on PATH.
export PATH="${PATH}:$_REPO_ROOT/.venv/bin"