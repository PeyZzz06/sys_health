# sys_health `v2.2.1`

[![CI](https://github.com/PeyZzz06/sys_health/actions/workflows/ci.yml/badge.svg)](https://github.com/PeyZzz06/sys_health/actions/workflows/ci.yml)


A single static C11 binary for Linux system health checks with zero runtime dependencies, designed for `FROM scratch` and `distroless` containers, `initramfs`, embedded systems, Kubernetes probes, and Nagios/Zabbix plugins.

## Design Discipline

`sys_health` is engineered to stay small, predictable, and auditable in minimal environments where `/bin/sh`, Python, `curl`, and shared libraries do not exist:

* **Single translation unit:** Everything lives in `sys_health.c` (strict C11).
* **Zero external dependencies:** Uses only standard POSIX/Linux libc headers and syscalls (`sysinfo(2)`, `statvfs(2)`, `/proc/meminfo`, `/proc/mounts`, `/sys/fs/cgroup/*`). Does not even link against `-lm` (`libm`).
* **Zero dynamic allocation:** No `malloc`/`calloc`/`free` anywhere in the codebase; all string formatting and device tracking use fixed, bounds-checked stack/static buffers (`snprintf`/`vsnprintf`).
* **Static & dynamic builds:** Compiles cleanly against both `musl` and `glibc`. A stripped static `musl` binary built with `musl-gcc -Os -static -s -std=c11 ...` weighs **~100–120 KB**—an honest footprint driven by `musl`'s floating-point `printf`, `sscanf`, `strtod`, and `strftime` routines rather than external bloat.
* **Static analysis clean:** Compiles with zero warnings under `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2` and passes GCC's static analyzer (`-fanalyzer`).

## Monitored Metrics

| Subsystem | Metrics Collected | Data Sources & Precision Details |
| :--- | :--- | :--- |
| **`load`** | Uptime, active process count, 1/5/15-minute load averages | `sysinfo(2)` and `getloadavg(3)`. Load is normalized against the container's **cgroup v2 CPU quota** (`/sys/fs/cgroup/cpu.max`) when present and lower than host cores; otherwise falls back to online CPUs (`_SC_NPROCESSORS_ONLN`). |
| **`mem`** | RAM usage & availability, Swap usage | Automatically detects **cgroup v2 memory limits** (`/sys/fs/cgroup/memory.max` and `memory.current`) when smaller than host RAM (labeled `RAM (cgroup)`). Otherwise parses `MemAvailable` from `/proc/meminfo` (falling back to `MemFree + Buffers + Cached` or `sysinfo(2)`), avoiding false alarms from Linux page cache. |
| **`disk`** | Block usage, free space, inode exhaustion | `statvfs(2)` on `/` by default, explicit `--path` targets, or all real mounts from `/proc/mounts`. Filters pseudo-filesystems (`proc`, `sysfs`, `tmpfs`, `overlay`, `cgroup2`, etc.), skips `/run/user/*` session FUSE mounts, unescapes octal mount paths (`\040`), and deduplicates bind mounts / Btrfs subvolumes by `f_fsid`. |

## Status Classification Model

Every evaluated check is assigned one of four states:

* **`OK`**: Metric is within normal operating bounds.
* **`INFO`**: Metric is elevated (`>= 75–80%` of the `WARN` threshold) or informational (e.g., active process count, unconfigured swap). Does not trigger a non-zero exit code.
* **`WARN`**: Metric reached or exceeded its warning threshold (`--*-warn`).
* **`CRIT`**: Metric reached or exceeded its critical threshold (`--*-crit`).

## CLI Options & Threshold Rules

```text
sys_health [OPTIONS] [PATH...]
```

### Output Modes

| Flag | Default | Description |
| :--- | :--- | :--- |
| `-j`, `--json` | off | Emit structured JSON (`tool`, `version`, `hostname`, `timestamp`, `findings[]`, `summary`). |
| `-n`, `--nagios` | off | Emit a single Nagios/Icinga/Zabbix-compatible line with `perfdata` (`\| metric=val;warn;crit;min;max`). |
| `-q`, `--quiet` | off | Suppress `OK`, `INFO`, and section headers; print only `[WARN]` and `[CRIT]` findings. |
| `--no-color` | off | Disable ANSI colors (also automatically disabled on non-TTY stdout or when `NO_COLOR` is set). |

### Subsystem Selection & Thresholds

| Flag | Default | Description |
| :--- | :--- | :--- |
| `-c`, `--check LIST` | `all` | Comma-separated subsystems to run: `load` (`cpu`), `mem` (`memory`), `disk` (`fs`), or `all`. Repeatable. |
| `-a`, `--all` | off | Scan all real mounted filesystems listed in `/proc/mounts` (deduplicated by `f_fsid`). |
| `-p`, `--path PATH` | `/` | Add a filesystem path to check (repeatable, up to 32 paths; positional paths are also accepted). |
| `--load-warn F` | `0.85` | CPU-normalized 1-minute load ratio for `WARN` (`> 0.0` and `<= 1000.0`). |
| `--load-crit F` | `1.00` | CPU-normalized 1-minute load ratio for `CRIT`. |
| `--mem-warn N` | `80` | RAM usage percentage (`1–99`) for `WARN`. |
| `--mem-crit N` | `90` | RAM usage percentage (`1–99`) for `CRIT`. |
| `--swap-warn N` | `60` | Swap usage percentage (`1–99`) for `WARN`. |
| `--swap-crit N` | `80` | Swap usage percentage (`1–99`) for `CRIT`. |
| `-w`, `--disk-warn N` | `80` | Disk block usage percentage (`1–99`) for `WARN` (`--warn-pct` is kept as an alias). |
| `--disk-crit N` | `90` | Disk block usage percentage (`1–99`) for `CRIT`. |
| `--inode-warn N` | `80` | Filesystem inode usage percentage (`1–99`) for `WARN`. |
| `--inode-crit N` | `90` | Filesystem inode usage percentage (`1–99`) for `CRIT`. |
| `-h`, `--help` | — | Print usage information and exit `0`. |
| `-V`, `--version` | — | Print version string (`sys_health 2.2.1`) and exit `0`. |

### Threshold Coherence Rules

1. **Auto-adjustment when `--*-crit` is omitted:** If you raise a `WARN` threshold above the default `CRIT` (for example, `--mem-warn 92` without `--mem-crit`), `CRIT` automatically adjusts to `warn + 1` (or `warn * 1.25` for load).
2. **Explicit `99%` guard:** Passing `--mem-warn 99`, `--swap-warn 99`, `--disk-warn 99`, or `--inode-warn 99` **without** an explicit `--*-crit` fails immediately with exit code `3` (`UNKNOWN`) and an error on `stderr`, preventing a configuration where `WARNING` is unreachable.
3. **Strict ordering:** Any configuration where `WARN > CRIT` fails immediately with exit code `3` (`UNKNOWN`).

## Exit Codes

Exit codes follow the **Monitoring Plugins (Nagios / Icinga / Zabbix)** specification:

| Code | State | Meaning |
| :--- | :--- | :--- |
| **`0`** | `OK` | All evaluated checks are `OK` or `INFO`. |
| **`1`** | `WARNING` | At least one check triggered `WARN`, and no check triggered `CRIT`. |
| **`2`** | `CRITICAL` | At least one check triggered `CRIT`. |
| **`3`** | `UNKNOWN` | Invalid CLI flag, out-of-range threshold, or contradictory `WARN`/`CRIT` bounds. |

## Building, Static Analysis & Testing

### Requirements

* Linux kernel (`/proc` mounted; optional `/sys/fs/cgroup` for cgroup v2 limits)
* C11 compiler (`gcc` or `clang`) and `make`
* Optional: `musl-gcc` + `musl-libc-static` for static builds

### Makefile Targets

```sh
make              # Build dynamically linked ./sys_health
make static       # Build stripped static ./sys_health-static using musl-gcc
make analyze      # Run GCC static analyzer (-fanalyzer)
make test         # Run CLI, JSON, Nagios, and exit code tests (0/2/3)
make test-static  # Run the test suite against ./sys_health-static
sudo make install # Install binary to /usr/local/bin/sys_health (supports PREFIX/DESTDIR)
make clean        # Remove compiled binaries
```

You can also override the Nagios `perfdata` buffer size at compile time (default `4096` bytes):

```sh
musl-gcc -Os -static -s -std=c11 -DNAGIOS_BUF=16384 -o sys_health-static sys_health.c
```

## Real-World Deployment Examples

### 1. `FROM scratch` Dockerfile (`HEALTHCHECK`)

Because `FROM scratch` has no `/bin/sh`, always use Docker's **exec form** (`["..."]`):

```dockerfile
FROM scratch
COPY my-service /usr/local/bin/my-service
COPY sys_health-static /usr/local/bin/sys_health

HEALTHCHECK --interval=30s --timeout=3s --start-period=5s --retries=3 \
  CMD ["/usr/local/bin/sys_health", "--quiet", "--check", "mem,disk", "--mem-warn", "85", "--mem-crit", "95", "/"]

ENTRYPOINT ["/usr/local/bin/my-service"]
```

### 2. Kubernetes `livenessProbe` / `readinessProbe` (`distroless`)

```yaml
apiVersion: v1
kind: Pod
metadata:
  name: api-worker
spec:
  containers:
    - name: worker
      image: gcr.io/distroless/static-debian12:nonroot
      command: ["/app/worker"]
      livenessProbe:
        exec:
          command:
            - /usr/local/bin/sys_health
            - --quiet
            - --check
            - mem,disk
            - --mem-warn
            - "85"
            - --mem-crit
            - "95"
            - /
        initialDelaySeconds: 10
        periodSeconds: 30
        timeoutSeconds: 3
        failureThreshold: 3
```

### 3. Nagios / Icinga / Zabbix Plugin Definition

```nagios
define command {
    command_name    check_sys_health
    command_line    /usr/local/bin/sys_health --nagios --all --load-warn $ARG1$ --load-crit $ARG2$ --mem-warn $ARG3$ --mem-crit $ARG4$
}
```

For Zabbix `UserParameter`:

```ini
UserParameter=system.health.nagios,/usr/local/bin/sys_health --nagios -a
UserParameter=system.health.json,/usr/local/bin/sys_health --json -a
```

### 4. Cron & `systemd` Timer

**Crontab** (logs to `syslog` only when a `WARNING` or `CRITICAL` occurs):

```cron
*/10 * * * * /usr/local/bin/sys_health --quiet --all || logger -p user.warning -t sys_health "host health threshold exceeded (exit=$?)"
```

**`systemd` service (`/etc/systemd/system/sys-health.service`):**

```ini
[Unit]
Description=System Health Check

[Service]
Type=oneshot
ExecStart=/usr/local/bin/sys_health --quiet --all
```

## Sample Output

### Human-Readable Console Output (`./sys_health --no-color`)

```text
=== System Health (Linux) — prod-node-01 (v2.2.1) ===

-- Uptime & Load --
[ OK ] Uptime                               14d 06h 22m
[INFO] Active processes                     142
[ OK ] Load average (1/5/15m)             0.48 / 0.52 / 0.45 (12% of 4.00 CPUs, warn 0.85 / crit 1.00)

-- Memory & Swap --
[ OK ] RAM                                  2.18 GiB / 7.64 GiB used (28.5%, warn 80% / crit 90%), 5.46 GiB available
[INFO] Swap                                 not configured

-- Filesystems --
[ OK ] /                                    18.40 GiB of 49.09 GiB used (37.5%, warn 80% / crit 90%), 28.15 GiB free

=== Summary: 3 OK | 0 WARN | 0 CRIT | 2 INFO ===
```

### Container Output with cgroup v2 Limits (`podman run --rm --memory=64m --cpus=0.5 sys_health:test --check load,mem --no-color`)

```text
=== System Health (Linux) — 778e7f0970fb (v2.2.1) ===

-- Uptime & Load --
[ OK ] Uptime                               0h 23m
[INFO] Active processes                     573
[CRIT] Load average (1/5/15m)             1.03 / 1.19 / 0.91 (205% of 0.50 CPUs cgroup, warn 0.85 / crit 1.00)

-- Memory & Swap --
[ OK ] RAM (cgroup)                         496.00 KiB / 64.00 MiB used (0.8%, warn 80% / crit 90%), 63.52 MiB available
[ OK ] Swap                                 0 B / 7.51 GiB used (0.0%, warn 60% / crit 80%)

=== Summary: 3 OK | 0 WARN | 1 CRIT | 1 INFO ===
```

### Structured JSON Output (`./sys_health --json --check load,mem | python3 -m json.tool`)

```json
{
    "tool": "sys_health",
    "version": "2.2.1",
    "hostname": "prod-node-01",
    "timestamp": "2026-12-16T15:00:00Z",
    "findings": [
        {
            "status": "OK",
            "category": "system",
            "item": "Uptime",
            "detail": "14d 06h 22m"
        },
        {
            "status": "INFO",
            "category": "system",
            "item": "Active processes",
            "detail": "142"
        },
        {
            "status": "OK",
            "category": "system",
            "item": "Load average (1/5/15m)",
            "detail": "0.48 / 0.52 / 0.45 (12% of 4.00 CPUs, warn 0.85 / crit 1.00)"
        },
        {
            "status": "OK",
            "category": "mem",
            "item": "RAM",
            "detail": "2.18 GiB / 7.64 GiB used (28.5%, warn 80% / crit 90%), 5.46 GiB available"
        },
        {
            "status": "INFO",
            "category": "mem",
            "item": "Swap",
            "detail": "not configured"
        }
    ],
    "summary": {
        "ok": 3,
        "warn": 0,
        "crit": 0,
        "info": 2
    }
}
```

### Nagios / Zabbix One-Liner (`./sys_health --nagios -a`)

```text
HEALTH OK - load=0.48(12%), ram=28.5%, disk(/)=37.5% | load1=0.48;3.40;4.00;0 load_ratio=0.12;0.85;1.00;0 ram_pct=28.5%;80;90;0;100 disk_root_pct=37.5%;80;90;0;100 inode_root_pct=4.2%;80;90;0;100
```

## Improvements Over Previous Versions

| Area | `v2.0.0` | `v2.1.0` | `v2.2.1` |
| :--- | :--- | :--- | :--- |
| **Container awareness** | Host-only (`/proc/meminfo` & `sysinfo`) | Host-only | Automatic **cgroup v2** RAM (`memory.max`/`current`) and CPU (`cpu.max`) detection with host fallback |
| **Severity levels** | `OK` / `INFO` / `WARN` (exit `0`/`1`) | `OK` / `INFO` / `WARN` / `CRIT` + `UNKNOWN` (exit `0`/`1`/`2`/`3`) | Same Monitoring Plugins aligned model |
| **Subsystem filtering** | All checks hardcoded | Bitmask `--check load,mem,disk,all` | Bitmask `--check load,mem,disk,all` |
| **Thresholds** | Disk `--warn-pct` only | Per-metric `--*-warn` and `--*-crit` with coherence guards | Same per-metric controls |
| **Monitoring integration** | Text + JSON | Text + JSON + `--nagios` with injective `perfdata` | Same + compile-time configurable `NAGIOS_BUF` (`-DNAGIOS_BUF=...`) |
| **Mount deduplication** | `/proc/mounts` filtering | Global `f_fsid` deduplication across `--all` and `--path` | Same global `f_fsid` deduplication |
| **Static linking** | Standard `glibc` | Zero `<math.h>` / `-lm`, static `musl` (`~100–120 KB`) | Zero `<math.h>` / `-lm`, static `musl` (`~100–120 KB`) |

## Technical Notes & Known Limitations

* **Linux-only:** Relies on Linux-specific `/proc/meminfo`, `/proc/mounts`, `/sys/fs/cgroup/*`, and `sysinfo(2)`. It does not target BSD or macOS.
* **cgroup v2 Swap & v1 fallback:** RAM and CPU quotas are automatically read from **cgroup v2** (`memory.max`, `memory.current`, `cpu.max`). Swap continues to reflect `/proc/meminfo` unless masked by LXCFS, and legacy cgroup v1 hierarchies are not queried.
* **Deduplication across `--all` and `--path`:** When `--all` is active, any path passed via `-p` / `--path` (or positionally) that resolves to an already-scanned `f_fsid` is skipped so the same filesystem is never reported or counted twice. Without `--all`, explicit `--path` arguments are always evaluated as requested.
* **Nagios `perfdata` buffer cap:** `perfdata` is buffered in a fixed 4096-byte buffer (`NAGIOS_BUF`, overridable at compile time with `-DNAGIOS_BUF=...`). On hosts with dozens of mounted filesystems, if the buffer fills up, `sys_health` stops appending metrics cleanly without breaking Nagios syntax and prints a single warning to `stderr` (`sys_health: perfdata truncated (too many mounts)`).

## Examples (`examples/`)

Ready-to-use templates for deploying `sys_health` in common environments:

* [`examples/Dockerfile.scratch`](examples/Dockerfile.scratch) — Drop-in `HEALTHCHECK` for `FROM scratch` / `distroless` containers using the GHCR image.
* [`examples/k8s-liveness.yaml`](examples/k8s-liveness.yaml) — Kubernetes `Pod` with `exec` liveness and readiness probes (and `cgroup v2` resource limits).
* [`examples/nagios-command.cfg`](examples/nagios-command.cfg) — Nagios / Icinga command and service definitions using `--nagios`.
* [`examples/sys-health.service`](examples/sys-health.service) & [`examples/sys-health.timer`](examples/sys-health.timer) — Periodic monitoring with `systemd` (no `cron` required).

## Privacy, Contributing & License

* **No telemetry:** `sys_health` makes zero network calls, opens no sockets, and writes no state files to disk.
* **Contributing & Issues:** Bug reports, `good first issue` contributions (such as `--prometheus` output, `--check fd`, or distro packaging), and pull requests are welcome via GitHub Issues.
* **License:** Distributed under the **MIT License** (see `LICENSE`).
