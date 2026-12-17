/*
 * sys_health.c — Minimalist Linux system health monitor
 *
 * Designed for FROM scratch / distroless containers, initramfs,
 * embedded systems, Kubernetes probes, and Nagios/Zabbix plugins.
 *
 * Discipline: single C11 file, zero runtime dependencies (not even libm),
 * no malloc, statically or dynamically linkable with musl/glibc.
 *
 * Dynamic build:
 *   cc -O2 -std=c11 -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -o sys_health sys_health.c
 *
 * Static build (single binary via musl, ~100-120 KB):
 *   musl-gcc -Os -static -s -std=c11 -Wall -Wextra -Wpedantic -o sys_health sys_health.c
 */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <ctype.h>
#include <errno.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PROG_NAME    "sys_health"
#define PROG_VERSION "2.2.0"

#define MAX_PATHS    32
#define MAX_DEVS     64
#define LINE_BUF     512
#define DETAIL_BUF   512
#ifndef NAGIOS_BUF
#define NAGIOS_BUF   4096
#endif

/* Subsystem bitmask */
#define CHK_LOAD  (1u << 0)
#define CHK_MEM   (1u << 1)
#define CHK_DISK  (1u << 2)
#define CHK_ALL   (CHK_LOAD | CHK_MEM | CHK_DISK)

/* Monitoring Plugins / Nagios-compatible exit codes */
#define EXIT_OK       0
#define EXIT_WARNING  1
#define EXIT_CRITICAL 2
#define EXIT_UNKNOWN  3

typedef enum { ST_OK, ST_INFO, ST_WARN, ST_CRIT } Status;

typedef struct {
    unsigned long long total;
    unsigned long long avail;
    unsigned long long swap_total;
    unsigned long long swap_free;
} MemSnapshot;

/* ==================== GLOBAL STATE ==================== */

static int pass_count = 0;
static int info_count = 0;
static int warn_count = 0;
static int crit_count = 0;

static int opt_json     = 0;
static int opt_nagios   = 0;
static int opt_quiet    = 0;
static int opt_all      = 0;
static int opt_no_color = 0;
static int json_first_entry = 1;

static unsigned int enabled_checks = CHK_ALL;

/* Configurable thresholds (WARN / CRIT) */
static double warn_load_ratio = 0.85;
static double crit_load_ratio = 1.00;
static int    warn_mem_pct    = 80;
static int    crit_mem_pct    = 90;
static int    warn_swap_pct   = 60;
static int    crit_swap_pct   = 80;
static int    warn_disk_pct   = 80;
static int    crit_disk_pct   = 90;
static int    warn_inode_pct  = 80;
static int    crit_inode_pct  = 90;

static int load_crit_set  = 0;
static int mem_crit_set   = 0;
static int swap_crit_set  = 0;
static int disk_crit_set  = 0;
static int inode_crit_set = 0;

static const char *c_ok   = "";
static const char *c_info = "";
static const char *c_warn = "";
static const char *c_crit = "";
static const char *c_bold = "";
static const char *c_rst  = "";

static const char *g_paths[MAX_PATHS];
static int g_path_count = 0;

/* Global filesystem deduplication by f_fsid */
static unsigned long seen_fsid[MAX_DEVS];
static size_t seen_count = 0;

/* Accumulators for --nagios mode */
static char   nagios_summary[NAGIOS_BUF];
static size_t nagios_summary_len = 0;
static char   nagios_perf[NAGIOS_BUF];
static size_t nagios_perf_len = 0;
static int    nagios_perf_truncated = 0;

/* ==================== OUTPUT UTILITIES ==================== */

static void init_colors(void) {
    const char *no_color_env = getenv("NO_COLOR");

    if (opt_json || opt_nagios || opt_no_color || !isatty(STDOUT_FILENO) ||
        (no_color_env != NULL && no_color_env[0] != '\0')) {
        return;
    }

    c_ok   = "\033[32m";
    c_info = "\033[36m";
    c_warn = "\033[33m";
    c_crit = "\033[31m";
    c_bold = "\033[1m";
    c_rst  = "\033[0m";
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
static void nagios_append_summary(const char *fmt, ...) {
    if (nagios_summary_len + 3 >= sizeof(nagios_summary)) return;

    if (nagios_summary_len > 0) {
        nagios_summary[nagios_summary_len++] = ',';
        nagios_summary[nagios_summary_len++] = ' ';
        nagios_summary[nagios_summary_len] = '\0';
    }

    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(nagios_summary + nagios_summary_len,
                      sizeof(nagios_summary) - nagios_summary_len,
                      fmt, args);
    va_end(args);

    if (n > 0) {
        size_t added = (size_t)n;
        if (nagios_summary_len + added >= sizeof(nagios_summary)) {
            nagios_summary_len = sizeof(nagios_summary) - 1;
        } else {
            nagios_summary_len += added;
        }
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
static void nagios_append_perf(const char *fmt, ...) {
    if (nagios_perf_len + 2 >= sizeof(nagios_perf)) {
        nagios_perf_truncated = 1;
        return;
    }

    if (nagios_perf_len > 0) {
        nagios_perf[nagios_perf_len++] = ' ';
        nagios_perf[nagios_perf_len] = '\0';
    }

    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(nagios_perf + nagios_perf_len,
                      sizeof(nagios_perf) - nagios_perf_len,
                      fmt, args);
    va_end(args);

    if (n > 0) {
        size_t added = (size_t)n;
        if (nagios_perf_len + added >= sizeof(nagios_perf)) {
            nagios_perf_len = sizeof(nagios_perf) - 1;
            nagios_perf_truncated = 1;
        } else {
            nagios_perf_len += added;
        }
    }
}

/*
 * Injective encoding for Nagios perfdata labels:
 *   - "/" root -> "root"
 *   - [A-Za-z0-9] and '-' are preserved as-is
 *   - Any other byte (including '_', '/', ' ') is escaped as _xx (lowercase hex)
 * Thus /a-b ("_2fa-b"), /a_b ("_2fa_5fb"), and /a b ("_2fa_20b") never collide.
 */
static void sanitize_perf_label(const char *path, char *out, size_t out_len) {
    static const char hex[] = "0123456789abcdef";

    if (out_len == 0) return;
    if (strcmp(path, "/") == 0) {
        snprintf(out, out_len, "root");
        return;
    }

    size_t j = 0;
    for (size_t i = 0; path[i] != '\0'; i++) {
        unsigned char c = (unsigned char)path[i];
        if (isalnum(c) || c == '-') {
            if (j + 1 >= out_len) break;
            out[j++] = (char)c;
        } else {
            if (j + 3 >= out_len) break;
            out[j++] = '_';
            out[j++] = hex[(c >> 4) & 0x0f];
            out[j++] = hex[c & 0x0f];
        }
    }
    if (j == 0 && out_len > 1) out[j++] = '_';
    out[j] = '\0';
}

static void print_json_escaped(const char *s) {
    putchar('"');
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
            case '"':  fputs("\\\"", stdout); break;
            case '\\': fputs("\\\\", stdout); break;
            case '\b': fputs("\\b", stdout);  break;
            case '\f': fputs("\\f", stdout);  break;
            case '\n': fputs("\\n", stdout);  break;
            case '\r': fputs("\\r", stdout);  break;
            case '\t': fputs("\\t", stdout);  break;
            default:
                if (c < 0x20) printf("\\u%04x", c);
                else putchar(c);
        }
    }
    putchar('"');
}

static const char *status_name(Status status) {
    switch (status) {
        case ST_CRIT: return "CRIT";
        case ST_WARN: return "WARN";
        case ST_OK:   return "OK";
        default:      return "INFO";
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 4, 5)))
#endif
static void report(Status status, const char *category, const char *item,
                   const char *fmt, ...) {
    char detail[DETAIL_BUF];
    va_list args;

    va_start(args, fmt);
    vsnprintf(detail, sizeof(detail), fmt, args);
    va_end(args);

    switch (status) {
        case ST_CRIT: crit_count++; break;
        case ST_WARN: warn_count++; break;
        case ST_OK:   pass_count++; break;
        default:      info_count++; break;
    }

    if (opt_nagios) return;
    if (opt_quiet && status != ST_WARN && status != ST_CRIT) return;

    if (opt_json) {
        if (!json_first_entry) fputs(",\n", stdout);
        json_first_entry = 0;

        fputs("    {\"status\": ", stdout);
        print_json_escaped(status_name(status));
        fputs(", \"category\": ", stdout);
        print_json_escaped(category);
        fputs(", \"item\": ", stdout);
        print_json_escaped(item);
        fputs(", \"detail\": ", stdout);
        print_json_escaped(detail);
        fputs("}", stdout);
    } else {
        const char *color = (status == ST_CRIT) ? c_crit
                          : (status == ST_WARN ? c_warn
                          : (status == ST_OK   ? c_ok : c_info));
        const char *label = (status == ST_CRIT) ? "CRIT"
                          : (status == ST_WARN ? "WARN"
                          : (status == ST_OK   ? " OK " : "INFO"));

        printf("[%s%s%s] %-36s %s\n", color, label, c_rst, item, detail);
    }
}

static void print_section(const char *title) {
    if (!opt_json && !opt_nagios && !opt_quiet) {
        printf("\n%s-- %s --%s\n", c_bold, title, c_rst);
    }
}

/* ==================== GENERAL UTILITIES ==================== */

static void fmt_bytes(unsigned long long bytes, char *out, size_t out_len) {
    static const char *const units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    const size_t nunits = sizeof(units) / sizeof(units[0]);

    double value = (double)bytes;
    size_t unit = 0;

    while (value >= 1024.0 && unit + 1 < nunits) {
        value /= 1024.0;
        unit++;
    }

    if (unit == 0) snprintf(out, out_len, "%.0f %s", value, units[unit]);
    else           snprintf(out, out_len, "%.2f %s", value, units[unit]);
}

static void get_host(char *buf, size_t len) {
    if (gethostname(buf, len) != 0) {
        snprintf(buf, len, "unknown");
        return;
    }
    buf[len - 1] = '\0';
}

static void format_timestamp(char *buf, size_t len) {
    time_t now = time(NULL);
    struct tm tm_utc;

    if (now == (time_t)-1 || gmtime_r(&now, &tm_utc) == NULL ||
        strftime(buf, len, "%Y-%m-%dT%H:%M:%SZ", &tm_utc) == 0) {
        snprintf(buf, len, "unknown");
    }
}

static void json_begin(void) {
    char host[256];
    char timestamp[64];

    get_host(host, sizeof(host));
    format_timestamp(timestamp, sizeof(timestamp));

    printf("{\n  \"tool\": \"%s\",\n  \"version\": \"%s\",\n  \"hostname\": ",
           PROG_NAME, PROG_VERSION);
    print_json_escaped(host);
    printf(",\n  \"timestamp\": ");
    print_json_escaped(timestamp);
    printf(",\n  \"findings\": [\n");
}

/* ==================== CGROUP v2 HELPERS ==================== */

/* Read a single unsigned long long from a cgroup v2 file.
 * Returns 0 on success, -1 if missing, unreadable, or set to "max". */
static int read_cgroup_ull(const char *path, unsigned long long *out) {
    FILE *fp = fopen(path, "r");
    if (fp == NULL) return -1;

    char buf[64];
    if (fgets(buf, sizeof(buf), fp) == NULL) {
        fclose(fp);
        return -1;
    }
    fclose(fp);

    if (strncmp(buf, "max", 3) == 0) return -1;

    char *end = NULL;
    errno = 0;
    unsigned long long val = strtoull(buf, &end, 10);
    if (errno != 0 || end == buf) return -1;

    *out = val;
    return 0;
}

/* Read effective CPU quota from cgroup v2 (/sys/fs/cgroup/cpu.max).
 * Format: "<quota> <period>" or "max <period>".
 * Returns effective CPUs (> 0.0) on success, or -1.0 if unlimited/unavailable. */
static double read_cgroup_cpus(void) {
    FILE *fp = fopen("/sys/fs/cgroup/cpu.max", "r");
    if (fp == NULL) return -1.0;

    char buf[64];
    if (fgets(buf, sizeof(buf), fp) == NULL) {
        fclose(fp);
        return -1.0;
    }
    fclose(fp);

    if (strncmp(buf, "max", 3) == 0) return -1.0;

    unsigned long long quota = 0, period = 0;
    if (sscanf(buf, "%llu %llu", &quota, &period) != 2 ||
        quota == 0 || period == 0) {
        return -1.0;
    }

    return (double)quota / (double)period;
}

/* ==================== 1. UPTIME & LOAD ==================== */

static void check_activity(void) {
    print_section("Uptime & Load");

    struct sysinfo si;
    if (sysinfo(&si) == 0) {
        unsigned long up = si.uptime;
        unsigned long days  = up / 86400UL;
        unsigned long hours = (up % 86400UL) / 3600UL;
        unsigned long mins  = (up % 3600UL) / 60UL;

        if (days > 0) {
            report(ST_OK, "system", "Uptime", "%lud %02luh %02lum", days, hours, mins);
        } else {
            report(ST_OK, "system", "Uptime", "%luh %02lum", hours, mins);
        }

        report(ST_INFO, "system", "Active processes", "%u", (unsigned)si.procs);
    } else {
        report(ST_INFO, "system", "Uptime", "unavailable (%s)", strerror(errno));
    }

    double load[3] = {0.0, 0.0, 0.0};
    int have_load = 0;

    if (getloadavg(load, 3) == 3) {
        have_load = 1;
    } else if (sysinfo(&si) == 0) {
        const double shift = 65536.0;
        load[0] = (double)si.loads[0] / shift;
        load[1] = (double)si.loads[1] / shift;
        load[2] = (double)si.loads[2] / shift;
        have_load = 1;
    }

    if (!have_load) {
        report(ST_INFO, "system", "Load average", "unavailable");
        return;
    }

    long host_cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (host_cpus < 1) host_cpus = 1;

    double cg_cpus = read_cgroup_cpus();
    double eff_cpus = (cg_cpus > 0.0 && cg_cpus < (double)host_cpus)
                      ? cg_cpus
                      : (double)host_cpus;
    int using_cg_cpu = (eff_cpus != (double)host_cpus);

    double ratio = load[0] / eff_cpus;
    double info_ratio = warn_load_ratio * 0.75;

    Status status = (ratio >= crit_load_ratio) ? ST_CRIT
                  : (ratio >= warn_load_ratio ? ST_WARN
                  : (ratio >= info_ratio      ? ST_INFO : ST_OK));

    report(status, "system", "Load average (1/5/15m)",
           "%.2f / %.2f / %.2f (%.0f%% of %.2f CPU%s%s, warn %.2f / crit %.2f)",
           load[0], load[1], load[2], ratio * 100.0,
           eff_cpus, (eff_cpus == 1.0) ? "" : "s",
           using_cg_cpu ? " cgroup" : "",
           warn_load_ratio, crit_load_ratio);

    nagios_append_summary("load=%.2f(%.0f%%)", load[0], ratio * 100.0);
    nagios_append_perf("load1=%.2f;%.2f;%.2f;0 load_ratio=%.2f;%.2f;%.2f;0",
                       load[0], warn_load_ratio * eff_cpus, crit_load_ratio * eff_cpus,
                       ratio, warn_load_ratio, crit_load_ratio);
}

/* ==================== 2. RAM & SWAP MEMORY ==================== */

static int mem_snapshot_meminfo(MemSnapshot *m) {
    FILE *fp = fopen("/proc/meminfo", "r");
    if (fp == NULL) return -1;

    unsigned long long mem_total = 0, mem_avail = 0;
    unsigned long long mem_free = 0, buffers = 0, cached = 0;
    unsigned long long swap_total = 0, swap_free = 0;

    char line[LINE_BUF];
    while (fgets(line, sizeof(line), fp) != NULL) {
        unsigned long long kb = 0;

        if (sscanf(line, "MemTotal: %llu kB", &kb) == 1)          mem_total = kb;
        else if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) mem_avail = kb;
        else if (sscanf(line, "MemFree: %llu kB", &kb) == 1)      mem_free = kb;
        else if (sscanf(line, "Buffers: %llu kB", &kb) == 1)      buffers = kb;
        else if (sscanf(line, "Cached: %llu kB", &kb) == 1)       cached = kb;
        else if (sscanf(line, "SwapTotal: %llu kB", &kb) == 1)    swap_total = kb;
        else if (sscanf(line, "SwapFree: %llu kB", &kb) == 1)     swap_free = kb;
    }
    fclose(fp);

    if (mem_total == 0) return -1;

    if (mem_avail == 0) mem_avail = mem_free + buffers + cached;
    if (mem_avail > mem_total) mem_avail = mem_total;

    m->total      = mem_total * 1024ULL;
    m->avail      = mem_avail * 1024ULL;
    m->swap_total = swap_total * 1024ULL;
    m->swap_free  = swap_free * 1024ULL;
    if (m->swap_free > m->swap_total) m->swap_free = m->swap_total;

    return 0;
}

static int mem_snapshot_sysinfo(MemSnapshot *m) {
    struct sysinfo si;
    if (sysinfo(&si) != 0) return -1;

    unsigned long long unit = (si.mem_unit != 0) ? (unsigned long long)si.mem_unit : 1ULL;

    m->total = (unsigned long long)si.totalram * unit;
    m->avail = ((unsigned long long)si.freeram + (unsigned long long)si.bufferram) * unit;
    if (m->avail > m->total) m->avail = m->total;

    m->swap_total = (unsigned long long)si.totalswap * unit;
    m->swap_free  = (unsigned long long)si.freeswap * unit;
    if (m->swap_free > m->swap_total) m->swap_free = m->swap_total;

    return 0;
}

static void check_memory(void) {
    print_section("Memory & Swap");

    MemSnapshot m;
    if (mem_snapshot_meminfo(&m) != 0 && mem_snapshot_sysinfo(&m) != 0) {
        report(ST_INFO, "mem", "Memory", "unavailable (%s)", strerror(errno));
        return;
    }

    unsigned long long cg_max = 0, cg_cur = 0;
    int using_cg_mem = 0;

    if (read_cgroup_ull("/sys/fs/cgroup/memory.max", &cg_max) == 0 &&
        read_cgroup_ull("/sys/fs/cgroup/memory.current", &cg_cur) == 0 &&
        cg_max > 0 && (m.total == 0 || cg_max < m.total)) {
        m.total = cg_max;
        m.avail = (cg_cur <= cg_max) ? (cg_max - cg_cur) : 0;
        using_cg_mem = 1;
    }

    if (m.total == 0) {
        report(ST_INFO, "mem", "RAM", "unknown total");
    } else {
        unsigned long long used = m.total - m.avail;
        double pct = (double)used * 100.0 / (double)m.total;
        double info_pct = (double)warn_mem_pct * 0.80;

        Status status = (pct >= (double)crit_mem_pct) ? ST_CRIT
                      : (pct >= (double)warn_mem_pct ? ST_WARN
                      : (pct >= info_pct             ? ST_INFO : ST_OK));

        char used_s[32], total_s[32], avail_s[32];
        fmt_bytes(used, used_s, sizeof(used_s));
        fmt_bytes(m.total, total_s, sizeof(total_s));
        fmt_bytes(m.avail, avail_s, sizeof(avail_s));

        report(status, "mem", using_cg_mem ? "RAM (cgroup)" : "RAM",
               "%s / %s used (%.1f%%, warn %d%% / crit %d%%), %s available",
               used_s, total_s, pct, warn_mem_pct, crit_mem_pct, avail_s);

        nagios_append_summary("ram=%.1f%%", pct);
        nagios_append_perf("ram_pct=%.1f%%;%d;%d;0;100",
                           pct, warn_mem_pct, crit_mem_pct);
    }

    if (m.swap_total == 0) {
        report(ST_INFO, "mem", "Swap", "not configured");
    } else {
        unsigned long long used = m.swap_total - m.swap_free;
        double pct = (double)used * 100.0 / (double)m.swap_total;
        double info_pct = (double)warn_swap_pct * 0.75;

        Status status = (pct >= (double)crit_swap_pct) ? ST_CRIT
                      : (pct >= (double)warn_swap_pct ? ST_WARN
                      : (pct >= info_pct              ? ST_INFO : ST_OK));

        char used_s[32], total_s[32];
        fmt_bytes(used, used_s, sizeof(used_s));
        fmt_bytes(m.swap_total, total_s, sizeof(total_s));

        report(status, "mem", "Swap",
               "%s / %s used (%.1f%%, warn %d%% / crit %d%%)",
               used_s, total_s, pct, warn_swap_pct, crit_swap_pct);

        nagios_append_summary("swap=%.1f%%", pct);
        nagios_append_perf("swap_pct=%.1f%%;%d;%d;0;100",
                           pct, warn_swap_pct, crit_swap_pct);
    }
}

/* ==================== 3. FILESYSTEMS ==================== */

static int fsid_already_seen(unsigned long fsid) {
    if (fsid == 0) return 0;

    for (size_t i = 0; i < seen_count; i++) {
        if (seen_fsid[i] == fsid) return 1;
    }
    if (seen_count < MAX_DEVS) {
        seen_fsid[seen_count++] = fsid;
    }
    return 0;
}

static void unescape_mount(char *s) {
    char *read = s;
    char *write = s;

    while (*read != '\0') {
        if (read[0] == '\\' && read[1] >= '0' && read[1] <= '7' &&
            read[2] >= '0' && read[2] <= '7' &&
            read[3] >= '0' && read[3] <= '7') {
            *write++ = (char)(((read[1] - '0') << 6) |
                              ((read[2] - '0') << 3) |
                               (read[3] - '0'));
            read += 4;
        } else {
            *write++ = *read++;
        }
    }
    *write = '\0';
}

static int is_pseudo_fs(const char *fstype) {
    static const char *const pseudo[] = {
        "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "ramfs",
        "cgroup", "cgroup2", "pstore", "bpf", "tracefs", "debugfs",
        "securityfs", "configfs", "fusectl", "mqueue", "hugetlbfs",
        "autofs", "binfmt_misc", "efivarfs", "nsfs", "overlay",
        "squashfs", "rpc_pipefs", "selinuxfs", NULL
    };

    for (size_t i = 0; pseudo[i] != NULL; i++) {
        if (strcmp(fstype, pseudo[i]) == 0) return 1;
    }
    return 0;
}

static void check_disk_from_statvfs(const char *path, const struct statvfs *vfs) {
    unsigned long long frsize = (vfs->f_frsize != 0)
                                ? (unsigned long long)vfs->f_frsize
                                : (unsigned long long)vfs->f_bsize;
    unsigned long long total = (unsigned long long)vfs->f_blocks * frsize;

    if (total == 0) {
        report(ST_INFO, "disk", path, "filesystem has no usable blocks");
        return;
    }

    unsigned long long free_blocks = (unsigned long long)vfs->f_bfree * frsize;
    unsigned long long avail = (unsigned long long)vfs->f_bavail * frsize;
    unsigned long long used = (free_blocks <= total) ? total - free_blocks : 0;
    double used_pct = (double)used * 100.0 / (double)total;
    double info_pct = (double)warn_disk_pct * 0.80;

    Status status = (used_pct >= (double)crit_disk_pct) ? ST_CRIT
                  : (used_pct >= (double)warn_disk_pct ? ST_WARN
                  : (used_pct >= info_pct              ? ST_INFO : ST_OK));

    char used_s[32], total_s[32], avail_s[32];
    fmt_bytes(used, used_s, sizeof(used_s));
    fmt_bytes(total, total_s, sizeof(total_s));
    fmt_bytes(avail, avail_s, sizeof(avail_s));

    report(status, "disk", path,
           "%s of %s used (%.1f%%, warn %d%% / crit %d%%), %s free",
           used_s, total_s, used_pct, warn_disk_pct, crit_disk_pct, avail_s);

    char label[64];
    sanitize_perf_label(path, label, sizeof(label));
    nagios_append_summary("disk(%s)=%.1f%%", path, used_pct);
    nagios_append_perf("disk_%s_pct=%.1f%%;%d;%d;0;100",
                       label, used_pct, warn_disk_pct, crit_disk_pct);

    if (vfs->f_files > 0) {
        unsigned long long iused = (vfs->f_ffree <= vfs->f_files)
                                   ? (unsigned long long)vfs->f_files -
                                     (unsigned long long)vfs->f_ffree
                                   : 0;
        double inode_pct = (double)iused * 100.0 / (double)vfs->f_files;

        if (inode_pct >= (double)crit_inode_pct) {
            report(ST_CRIT, "inode", path,
                   "inodes critical (%.1f%% used, warn %d%% / crit %d%%)",
                   inode_pct, warn_inode_pct, crit_inode_pct);
        } else if (inode_pct >= (double)warn_inode_pct) {
            report(ST_WARN, "inode", path,
                   "inodes elevated (%.1f%% used, warn %d%% / crit %d%%)",
                   inode_pct, warn_inode_pct, crit_inode_pct);
        }

        nagios_append_perf("inode_%s_pct=%.1f%%;%d;%d;0;100",
                           label, inode_pct, warn_inode_pct, crit_inode_pct);
    }
}

static int check_disk(const char *path, int deduplicate) {
    struct statvfs vfs;

    if (statvfs(path, &vfs) != 0) {
        report(ST_INFO, "disk", path, "not accessible (%s)", strerror(errno));
        return 1;
    }

    if (deduplicate && fsid_already_seen(vfs.f_fsid)) {
        return 0;
    }

    check_disk_from_statvfs(path, &vfs);
    return 1;
}

/* Check all non-pseudo filesystems in /proc/mounts without duplicates. */
static int check_all_mounts(void) {
    FILE *fp = fopen("/proc/mounts", "r");
    if (fp == NULL) {
        report(ST_INFO, "disk", "Disks",
               "failed to read /proc/mounts (%s)", strerror(errno));
        return 0;
    }

    char line[LINE_BUF];
    int checked = 0;

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *save = NULL;
        char *device = strtok_r(line, " \t\n", &save);
        char *mountpoint = strtok_r(NULL, " \t\n", &save);
        char *fstype = strtok_r(NULL, " \t\n", &save);

        if (device == NULL || mountpoint == NULL || fstype == NULL) continue;
        if (is_pseudo_fs(fstype)) continue;
        if (strncmp(mountpoint, "/run/user/", 10) == 0) continue;

        unescape_mount(mountpoint);

        struct statvfs vfs;
        if (statvfs(mountpoint, &vfs) != 0) {
            report(ST_INFO, "disk", mountpoint, "not accessible (%s)", strerror(errno));
            checked++;
            continue;
        }

        if (fsid_already_seen(vfs.f_fsid)) continue;

        check_disk_from_statvfs(mountpoint, &vfs);
        checked++;
    }
    fclose(fp);

    return checked;
}

/* ==================== CLI & ENTRY POINT ==================== */

static int parse_pct_arg(const char *flag, const char *arg, int *out) {
    char *end = NULL;
    errno = 0;
    long value = strtol(arg, &end, 10);

    if (errno != 0 || end == arg || *end != '\0' || value < 1 || value > 99) {
        fprintf(stderr, "%s: invalid value for %s: '%s' (expected 1-99)\n",
                PROG_NAME, flag, arg);
        return -1;
    }
    *out = (int)value;
    return 0;
}

static int parse_double_arg(const char *flag, const char *arg, double *out) {
    char *end = NULL;
    errno = 0;
    double value = strtod(arg, &end);

    /* value == value filters NaN; value <= 0.0 and value > 1000.0 filter -Inf/+Inf */
    if (errno != 0 || end == arg || *end != '\0' ||
        !(value == value) || value <= 0.0 || value > 1000.0) {
        fprintf(stderr, "%s: invalid value for %s: '%s' (expected > 0.0 and <= 1000.0)\n",
                PROG_NAME, flag, arg);
        return -1;
    }
    *out = value;
    return 0;
}

static int parse_checks_arg(const char *arg, unsigned int *mask_out, int *first_flag) {
    char buf[128];
    if (strlen(arg) >= sizeof(buf)) {
        fprintf(stderr, "%s: --check list too long\n", PROG_NAME);
        return -1;
    }
    snprintf(buf, sizeof(buf), "%s", arg);

    if (*first_flag) {
        *mask_out = 0;
        *first_flag = 0;
    }

    char *save = NULL;
    char *tok = strtok_r(buf, ",", &save);
    if (tok == NULL) {
        fprintf(stderr, "%s: --check requires at least one subsystem (load,mem,disk,all)\n",
                PROG_NAME);
        return -1;
    }

    while (tok != NULL) {
        if (strcmp(tok, "all") == 0) {
            *mask_out |= CHK_ALL;
        } else if (strcmp(tok, "load") == 0 || strcmp(tok, "cpu") == 0) {
            *mask_out |= CHK_LOAD;
        } else if (strcmp(tok, "mem") == 0 || strcmp(tok, "memory") == 0) {
            *mask_out |= CHK_MEM;
        } else if (strcmp(tok, "disk") == 0 || strcmp(tok, "fs") == 0) {
            *mask_out |= CHK_DISK;
        } else {
            fprintf(stderr,
                    "%s: unknown subsystem in --check: '%s' (use load,mem,disk,all)\n",
                    PROG_NAME, tok);
            return -1;
        }
        tok = strtok_r(NULL, ",", &save);
    }

    return 0;
}

static void add_path(const char *path) {
    if (g_path_count >= MAX_PATHS) {
        fprintf(stderr, "%s: too many paths (maximum %d); ignoring '%s'\n",
                PROG_NAME, MAX_PATHS, path);
        return;
    }
    g_paths[g_path_count++] = path;
}

static void print_usage(FILE *out, const char *prog) {
    fprintf(out,
        "Usage: %s [OPTIONS] [PATH...]\n\n"
        "Minimalist Linux system health monitor (containers, embedded systems,\n"
        "Kubernetes probes, and Nagios/Zabbix plugins).\n\n"
        "Output options:\n"
        "  -j, --json            Structured JSON output\n"
        "  -n, --nagios          Single-line Nagios/Zabbix output (exit 0/1/2/3)\n"
        "  -q, --quiet           Print only warnings and critical findings ([WARN]/[CRIT])\n"
        "      --no-color        Disable ANSI colors (also respects NO_COLOR)\n\n"
        "Selection & thresholds:\n"
        "  -c, --check LIST      Subsystems to evaluate: load,mem,disk,all (default: all)\n"
        "  -a, --all             Check all real filesystems in /proc/mounts\n"
        "  -p, --path PATH       Add a filesystem path to check (repeatable)\n"
        "      --load-warn F     Per-CPU load WARN threshold (default: 0.85)\n"
        "      --load-crit F     Per-CPU load CRIT threshold (default: 1.00)\n"
        "      --mem-warn N      RAM WARN threshold %% (1-98 without --mem-crit, default: 80)\n"
        "      --mem-crit N      RAM CRIT threshold %% (1-99, default: 90)\n"
        "      --swap-warn N     Swap WARN threshold %% (1-98 without --swap-crit, default: 60)\n"
        "      --swap-crit N     Swap CRIT threshold %% (1-99, default: 80)\n"
        "  -w, --disk-warn N     Disk WARN threshold %% (1-98 without --disk-crit, default: 80)\n"
        "      --disk-crit N     Disk CRIT threshold %% (1-99, default: 90)\n"
        "      --warn-pct N      Alias for --disk-warn\n"
        "      --inode-warn N    Inode WARN threshold %% (1-98 without --inode-crit, default: 80)\n"
        "      --inode-crit N    Inode CRIT threshold %% (1-99, default: 90)\n"
        "  -h, --help            Show this help message\n"
        "  -V, --version         Show version information\n\n"
        "Exit codes (Monitoring Plugins aligned):\n"
        "  0 = OK   1 = WARNING   2 = CRITICAL   3 = UNKNOWN (usage/config error)\n\n"
        "Examples:\n"
        "  %s --check mem,disk --mem-warn 80 --mem-crit 92 /\n"
        "  %s --nagios -a\n"
        "  %s --json --check load --load-warn 1.0 --load-crit 2.0\n",
        prog, prog, prog, prog);
}

int main(int argc, char *argv[]) {
    enum {
        OPT_NO_COLOR = 1000,
        OPT_LOAD_WARN,
        OPT_LOAD_CRIT,
        OPT_MEM_WARN,
        OPT_MEM_CRIT,
        OPT_SWAP_WARN,
        OPT_SWAP_CRIT,
        OPT_DISK_CRIT,
        OPT_INODE_WARN,
        OPT_INODE_CRIT
    };

    static const struct option long_opts[] = {
        {"json",       no_argument,       NULL, 'j'},
        {"nagios",     no_argument,       NULL, 'n'},
        {"quiet",      no_argument,       NULL, 'q'},
        {"check",      required_argument, NULL, 'c'},
        {"all",        no_argument,       NULL, 'a'},
        {"path",       required_argument, NULL, 'p'},
        {"load-warn",  required_argument, NULL, OPT_LOAD_WARN},
        {"load-crit",  required_argument, NULL, OPT_LOAD_CRIT},
        {"mem-warn",   required_argument, NULL, OPT_MEM_WARN},
        {"mem-crit",   required_argument, NULL, OPT_MEM_CRIT},
        {"swap-warn",  required_argument, NULL, OPT_SWAP_WARN},
        {"swap-crit",  required_argument, NULL, OPT_SWAP_CRIT},
        {"disk-warn",  required_argument, NULL, 'w'},
        {"warn-pct",   required_argument, NULL, 'w'},
        {"disk-crit",  required_argument, NULL, OPT_DISK_CRIT},
        {"inode-warn", required_argument, NULL, OPT_INODE_WARN},
        {"inode-crit", required_argument, NULL, OPT_INODE_CRIT},
        {"no-color",   no_argument,       NULL, OPT_NO_COLOR},
        {"help",       no_argument,       NULL, 'h'},
        {"version",    no_argument,       NULL, 'V'},
        {NULL, 0, NULL, 0}
    };

    int first_check_flag = 1;
    int opt;

    while ((opt = getopt_long(argc, argv, "jnqc:ap:w:hV", long_opts, NULL)) != -1) {
        switch (opt) {
            case 'j':
                opt_json = 1;
                opt_nagios = 0;
                break;
            case 'n':
                opt_nagios = 1;
                opt_json = 0;
                break;
            case 'q':
                opt_quiet = 1;
                break;
            case 'c':
                if (parse_checks_arg(optarg, &enabled_checks, &first_check_flag) != 0) {
                    return EXIT_UNKNOWN;
                }
                break;
            case 'a':
                opt_all = 1;
                break;
            case 'p':
                add_path(optarg);
                break;
            case OPT_LOAD_WARN:
                if (parse_double_arg("--load-warn", optarg, &warn_load_ratio) != 0) {
                    return EXIT_UNKNOWN;
                }
                break;
            case OPT_LOAD_CRIT:
                if (parse_double_arg("--load-crit", optarg, &crit_load_ratio) != 0) {
                    return EXIT_UNKNOWN;
                }
                load_crit_set = 1;
                break;
            case OPT_MEM_WARN:
                if (parse_pct_arg("--mem-warn", optarg, &warn_mem_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                break;
            case OPT_MEM_CRIT:
                if (parse_pct_arg("--mem-crit", optarg, &crit_mem_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                mem_crit_set = 1;
                break;
            case OPT_SWAP_WARN:
                if (parse_pct_arg("--swap-warn", optarg, &warn_swap_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                break;
            case OPT_SWAP_CRIT:
                if (parse_pct_arg("--swap-crit", optarg, &crit_swap_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                swap_crit_set = 1;
                break;
            case 'w':
                if (parse_pct_arg("--disk-warn", optarg, &warn_disk_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                break;
            case OPT_DISK_CRIT:
                if (parse_pct_arg("--disk-crit", optarg, &crit_disk_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                disk_crit_set = 1;
                break;
            case OPT_INODE_WARN:
                if (parse_pct_arg("--inode-warn", optarg, &warn_inode_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                break;
            case OPT_INODE_CRIT:
                if (parse_pct_arg("--inode-crit", optarg, &crit_inode_pct) != 0) {
                    return EXIT_UNKNOWN;
                }
                inode_crit_set = 1;
                break;
            case OPT_NO_COLOR:
                opt_no_color = 1;
                break;
            case 'h':
                print_usage(stdout, argv[0]);
                return EXIT_OK;
            case 'V':
                printf("%s %s\n", PROG_NAME, PROG_VERSION);
                return EXIT_OK;
            default:
                print_usage(stderr, argv[0]);
                return EXIT_UNKNOWN;
        }
    }

    /* Reject warn == 99 without an explicit --*-crit so WARNING remains reachable */
    if ((warn_mem_pct == 99 && !mem_crit_set) ||
        (warn_swap_pct == 99 && !swap_crit_set) ||
        (warn_disk_pct == 99 && !disk_crit_set) ||
        (warn_inode_pct == 99 && !inode_crit_set)) {
        fprintf(stderr,
                "%s: a 99%% WARN threshold requires specifying --*-crit explicitly\n",
                PROG_NAME);
        return EXIT_UNKNOWN;
    }

    /* Automatic coherence between WARN and CRIT thresholds */
    if (!load_crit_set && warn_load_ratio >= crit_load_ratio) {
        crit_load_ratio = warn_load_ratio * 1.25;
    }
    if (!mem_crit_set && warn_mem_pct >= crit_mem_pct) {
        crit_mem_pct = warn_mem_pct + 1;
    }
    if (!swap_crit_set && warn_swap_pct >= crit_swap_pct) {
        crit_swap_pct = warn_swap_pct + 1;
    }
    if (!disk_crit_set && warn_disk_pct >= crit_disk_pct) {
        crit_disk_pct = warn_disk_pct + 1;
    }
    if (!inode_crit_set && warn_inode_pct >= crit_inode_pct) {
        crit_inode_pct = warn_inode_pct + 1;
    }

    if (warn_load_ratio > crit_load_ratio ||
        warn_mem_pct > crit_mem_pct ||
        warn_swap_pct > crit_swap_pct ||
        warn_disk_pct > crit_disk_pct ||
        warn_inode_pct > crit_inode_pct) {
        fprintf(stderr, "%s: WARN thresholds cannot exceed CRIT thresholds\n", PROG_NAME);
        return EXIT_UNKNOWN;
    }

    for (int i = optind; i < argc; i++) {
        add_path(argv[i]);
    }

    init_colors();

    if (opt_json) {
        json_begin();
    } else if (!opt_nagios) {
        char host[256];
        get_host(host, sizeof(host));
        printf("%s=== System Health (Linux) — %s (v%s) ===%s\n",
               c_bold, host, PROG_VERSION, c_rst);
    }

    if (enabled_checks & CHK_LOAD) {
        check_activity();
    }

    if (enabled_checks & CHK_MEM) {
        check_memory();
    }

    if (enabled_checks & CHK_DISK) {
        print_section("Filesystems");

        int checked = 0;
        if (opt_all) {
            checked += check_all_mounts();
        }

        if (g_path_count == 0 && !opt_all) {
            checked += check_disk("/", 0);
        } else {
            for (int i = 0; i < g_path_count; i++) {
                checked += check_disk(g_paths[i], opt_all);
            }
        }

        if (checked == 0) {
            report(ST_INFO, "disk", "Disks",
                   "no filesystems were checked");
        }
    }

    if (opt_nagios) {
        const char *state = (crit_count > 0) ? "CRITICAL"
                          : (warn_count > 0 ? "WARNING" : "OK");
        if (nagios_perf_len > 0) {
            printf("HEALTH %s - %s | %s\n",
                   state,
                   (nagios_summary_len > 0) ? nagios_summary : "no checks",
                   nagios_perf);
        } else {
            printf("HEALTH %s - %s\n",
                   state,
                   (nagios_summary_len > 0) ? nagios_summary : "no checks");
        }
        if (nagios_perf_truncated) {
            fprintf(stderr, "%s: perfdata truncated (too many mounts)\n", PROG_NAME);
        }
    } else if (opt_json) {
        printf("\n  ],\n  \"summary\": {\"ok\": %d, \"warn\": %d, \"crit\": %d, \"info\": %d}\n}\n",
               pass_count, warn_count, crit_count, info_count);
    } else {
        printf("\n%s=== Summary: %d OK | %d WARN | %d CRIT | %d INFO ===%s\n",
               c_bold, pass_count, warn_count, crit_count, info_count, c_rst);
    }

    if (crit_count > 0) return EXIT_CRITICAL;
    if (warn_count > 0) return EXIT_WARNING;
    return EXIT_OK;
}
