# Security Policy

## Supported Versions

`sys_health` is a small, single-binary utility. Security fixes are only
provided for the latest 2.1.x release line.

| Version | Supported          |
| :------ | :----------------- |
| 2.1.x   | :white_check_mark: |
| < 2.1   | :x:                |

The latest release and its static `musl` asset are published on the
[Releases](https://github.com/PeyZzz06/sys_health/releases) page.

---

## Reporting a Vulnerability

Please **do not open a public GitHub issue** for security-sensitive reports.

1. Use GitHub's private vulnerability reporting:
   **Security → Advisories → Report a vulnerability**
   (or the *Report a vulnerability* button in the **Security** tab).
2. If private reporting is unavailable, contact the maintainer directly
   through the email listed on the GitHub profile.

Please include:

- `sys_health --version` and the exact command line used.
- How the binary was obtained (Release asset, built from source, distro package).
- Architecture, kernel version, and libc (`musl` vs `glibc`).
- Environment details relevant to the issue (container runtime, `FROM scratch`,
  Kubernetes, Nagios/Zabbix, unusual mounts or user namespaces).
- A minimal reproducer or proof of concept, if applicable.

Best-effort response times: acknowledgement within **3 business days** and an
initial assessment within **7 days**. This is a personal open-source project
with no bug bounty program.

---

## Threat Model & Security Properties

`sys_health` is designed as a **read-only, local diagnostic utility** for
auditing and monitoring Linux hosts, containers, and minimal images.

### What it does

- Reads kernel-provided data: `/proc/meminfo`, `/proc/mounts`, `sysinfo(2)`,
  `getloadavg(3)`, `statvfs(2)`, `gethostname(2)`, and the current UTC time.
- Parses CLI arguments and prints human-readable, JSON, or Monitoring Plugins
  (`--nagios`) output to `stdout` / `stderr`.
- Returns Monitoring Plugins-aligned exit codes: `0` OK, `1` WARNING,
  `2` CRITICAL, `3` UNKNOWN.

### What it explicitly does not do

- **No network activity:** no sockets, DNS, HTTP, or telemetry.
- **No file writes:** no state files, caches, logs, or temporary files.
- **No process execution:** no `system(3)`, `popen(3)`, `exec*`, or shell calls.
- **No dynamic memory allocation:** no `malloc`/`calloc`/`realloc`/`free`.
- **No privilege escalation mechanisms:** no `setuid`/`setgid` helpers and no
  reliance on being root. Running as an unprivileged user is the intended mode.
- **No dynamic library loading:** no `dlopen` and no `-lm` / `libm` linkage.

### Build and implementation guarantees

- Single C11 translation unit (`sys_health.c`), auditable in a few minutes.
- All formatting uses bounded buffers and `snprintf`/`vsnprintf`
  (`LINE_BUF=512`, `DETAIL_BUF=512`, `NAGIOS_BUF=4096`, `MAX_PATHS=32`,
  `MAX_DEVS=64`).
- Compiles cleanly under `-Wall -Wextra -Wpedantic -Wshadow -Wformat=2`.
- Passes GCC static analysis (`make analyze`, `-fanalyzer`).
- Static release binary is built with `musl-gcc -Os -static -s` and verified
  with `file`/`ldd` in CI to contain no dynamic dependencies.
- JSON output escapes control characters (`\"`, `\\`, `\b`, `\f`, `\n`, `\r`,
  `\t`, and `\u00xx` for other bytes `< 0x20`).
- Nagios perfdata labels are sanitized with an injective encoding so distinct
  mount paths cannot collide in `perfdata`.

---

## Hardening & Deployment Recommendations

- **Do not install `sys_health` setuid or setgid.** It does not require
  privileges and should run as a normal user.
- **Run as non-root where possible**, for example in a `FROM scratch` image
  using `USER nonroot` or in a Kubernetes `securityContext` with
  `runAsNonRoot: true`.
- **Verify release artifacts** (checksum/signature if provided, or build from
  source) before using them in production or security-sensitive pipelines.
- **Prefer `--json` when consuming output from untrusted mount namespaces**
  or when rendering into a terminal/HTML dashboard: JSON escapes control
  characters, whereas human-readable mode prints mount paths and details as
  returned by the kernel.
- **Use timeouts around `--all` on hosts with network filesystems** (NFS,
  CIFS, FUSE). `statvfs(2)` on an unresponsive mount can block; wrap the call
  with `timeout(1)` or a systemd `TimeoutStartSec=`/`TimeoutStopSec=` limit.
- **Treat `/proc` as trusted input.** If `/proc` itself is attacker-controlled
  (compromised kernel, hostile VM boundary), no userspace health monitor can
  provide reliable results.

---

## Known Limitations (Non-Goals)

The following are known limitations, not vulnerabilities:

- **Linux-only** by design (`/proc`, `sysinfo(2)`, `statvfs(2)`).
- **Host-level metrics in containers:** `/proc/meminfo` and `sysinfo(2)`
  report host values unless masked by LXCFS. cgroup v2 limit awareness is not
  implemented in 2.1.x.
- **No authentication, encryption, or network protocol:** output is local text
  or JSON; transport is the caller's responsibility.
- **Not an IDS, scanner, or sandbox:** `sys_health` reports resource and
  filesystem health only. It does not inspect processes, binaries, packets, or
  vulnerabilities.
- **Fixed perfdata buffer:** on hosts with many mounts, perfdata may be
  truncated; truncation is reported once on `stderr` without breaking Nagios
  syntax.

---

## Disclosure Policy

- Reports are handled privately until a fix or mitigation is available.
- Once a fix is released, a GitHub Security Advisory and release notes may be
  published with credit to the reporter unless anonymity is requested.
- If a report is determined to be out of scope or expected behavior, the
  reasoning will be documented in the advisory or issue tracker.
