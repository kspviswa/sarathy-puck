# Serial capture logs (satellites firmware)

| File | Purpose |
|------|---------|
| `latest.log` | **Canonical path** — current/most recent monitor session (overwritten on each `./scripts/monitor-satellites.sh` start). Agents and humans should read this first when debugging. |
| `session-YYYYMMDD-HHMMSS.log` | One file per monitor run; kept for history within this folder. |

Generate logs with:

```bash
./scripts/monitor-satellites.sh
```

**Capture:** Serial output is written **continuously** while the script runs (`tee` to both files). You can stop with **Ctrl+C** or the monitor’s **Ctrl+]** — the log file remains and agents can read `latest.log` immediately afterward.

**Note:** Closing the terminal also keeps whatever was already tee’d. Only one process should open the USB port (don’t flash and monitor at the same time).

Log contents are gitignored; this README stays in the repo.