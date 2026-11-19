#!/usr/bin/env bash
# Simple serial monitor + log (no idf.py monitor, which hangs when backgrounded/piped).
# Ctrl+C quits cleanly. Logs: logs/serial/latest.log and session-*.log
# Add RESET=1 to reset the board on start.
set -o pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
source "$ROOT/scripts/env.sh" >/dev/null 2>&1
PY="${IDF_PYTHON_ENV_PATH:-}/bin/python3"; [[ -x "$PY" ]] || PY=python3
export PORT="${ESPPORT:-/dev/cu.usbmodem1101}"
export LOG_DIR="$ROOT/logs/serial"
mkdir -p "$LOG_DIR"
export SESSION="$LOG_DIR/session-$(date +%Y%m%d-%H%M%S).log"
export LATEST="$LOG_DIR/latest.log"
exec "$PY" - <<'PY'
import os, sys, time, serial
port = os.environ["PORT"]
s = serial.Serial()
s.port = port; s.baudrate = 115200; s.timeout = 0.5
s.dtr = False; s.rts = False   # set before open: avoids dropping the S3 into download mode
s.open()
if os.environ.get("RESET"):
    s.dtr = False; s.rts = True; time.sleep(0.1); s.rts = False
files = [open(os.environ["LATEST"], "w"), open(os.environ["SESSION"], "w")]
print(f"Logging {port} -> {os.environ['LATEST']} (Ctrl+C to quit)", file=sys.stderr)
try:
    while True:
        line = s.readline()
        if not line:
            continue
        txt = line.decode(errors="replace")
        sys.stdout.write(txt); sys.stdout.flush()
        for f in files:
            f.write(txt); f.flush()
except KeyboardInterrupt:
    pass
finally:
    s.close()
    for f in files: f.close()
PY
