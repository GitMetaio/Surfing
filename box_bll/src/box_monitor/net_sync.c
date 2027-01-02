#define _GNU_SOURCE
#include "net_sync.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <libgen.h>
#include <limits.h>
#include <linux/if_addr.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef NET_SYNC_MODULE_DIR
#define NET_SYNC_MODULE_DIR "/data/adb/modules/Surfing"
#endif

#define SYS_IP "/system/bin/ip"
#define SYS_IPTABLES "/system/bin/iptables"
#define SYS_IP6TABLES "/system/bin/ip6tables"
#define SYS_IPTABLES_RESTORE "/system/bin/iptables-restore"
#define SYS_IP6TABLES_RESTORE "/system/bin/ip6tables-restore"
#define SYS_DUMPSYS "/system/bin/dumpsys"

#define MARK_ID "16777216/16777216"
#define MARK_MATCH "fwmark 0x1000000/0x1000000 lookup 2024"
#define TABLE_ID "2024"
#define ROUTE_MATCH "local default dev lo"

#define MAX_LIST_ITEMS 64
#define MAX_ITEM_LEN 64
#define MAX_ADDRS_LIMIT 4096
#define MAX_IFACES 128
#define REPAIR_LIMIT 1

typedef struct {
    char scripts_dir[PATH_MAX];
    char box_path[PATH_MAX];
    char run_path[PATH_MAX];
    char state_dir[PATH_MAX];
    char bin_name[64];
    char ipv6[32];
    char proxy_method[32];
    char proxy_mode[32];
    char tproxy_port[16];
    char redir_port[16];
    char clash_dns_port[16];
    char fake_ip_range6[64];
    char tun_device[64];
    int mihomo_dns_forward;
    int enable_ap_proxy;
    int enable_network_service_control;
    char ap_list[MAX_LIST_ITEMS][MAX_ITEM_LEN];
    size_t ap_count;
    char ipv6_exclude[MAX_LIST_ITEMS][MAX_ITEM_LEN];
    size_t ipv6_exclude_count;
} sync_config_t;

typedef struct {
    char (*all)[64];
    size_t all_count;
    size_t all_cap;
    char (*v4)[64];
    size_t v4_count;
    size_t v4_cap;
    char (*v6)[64];
    size_t v6_count;
    size_t v6_cap;
    char global_v4_ifaces[MAX_IFACES][IFNAMSIZ];
    size_t global_v4_iface_count;
    char global_v6_ifaces[MAX_IFACES][IFNAMSIZ];
    size_t global_v6_iface_count;
} addr_snapshot_t;

static void snap_init(addr_snapshot_t *snap) {
    memset(snap, 0, sizeof(*snap));
}

static void snap_reset(addr_snapshot_t *snap) {
    snap->all_count = 0;
    snap->v4_count = 0;
    snap->v6_count = 0;
    snap->global_v4_iface_count = 0;
    snap->global_v6_iface_count = 0;
}

static void snap_free(addr_snapshot_t *snap) {
    free(snap->all);
    free(snap->v4);
    free(snap->v6);
    memset(snap, 0, sizeof(*snap));
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} strbuf_t;

/* ---------- dynamic string buffer ---------- */

static void sb_init(strbuf_t *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static void sb_free(strbuf_t *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static int sb_reserve(strbuf_t *sb, size_t extra) {
    if (sb->len + extra + 1 <= sb->cap) return 0;
    size_t new_cap = sb->cap ? sb->cap * 2 : 512;
    while (new_cap < sb->len + extra + 1) {
        if (new_cap > (size_t)1024 * 1024 * 4) return -1;
        new_cap *= 2;
    }
    char *p = realloc(sb->data, new_cap);
    if (!p) return -1;
    sb->data = p;
    sb->cap = new_cap;
    return 0;
}

static int sb_appendf(strbuf_t *sb, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return -1;
    }
    if (sb_reserve(sb, (size_t)n) != 0) {
        va_end(ap2);
        return -1;
    }
    vsnprintf(sb->data + sb->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    sb->len += (size_t)n;
    return 0;
}

/* ---------- RFC 1321 MD5 (for net.addr.sig compatibility with net.event) ---------- */

typedef struct {
    uint32_t state[4];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} md5_ctx_t;

static uint32_t md5_rotl(uint32_t x, uint32_t n) {
    return (x << n) | (x >> (32u - n));
}

static void md5_transform(md5_ctx_t *ctx, const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
    };
    static const uint32_t s[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };

    uint32_t m[16];
    for (int i = 0; i < 16; i++) {
        m[i] = (uint32_t)block[i * 4] |
               ((uint32_t)block[i * 4 + 1] << 8) |
               ((uint32_t)block[i * 4 + 2] << 16) |
               ((uint32_t)block[i * 4 + 3] << 24);
    }

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];

    for (uint32_t i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5 * i + 1) & 15u;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15u;
        } else {
            f = c ^ (b | (~d));
            g = (7 * i) & 15u;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + md5_rotl(a + f + k[i] + m[g], s[i]);
        a = tmp;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
}

static void md5_init(md5_ctx_t *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu;
    ctx->state[3] = 0x10325476u;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

static void md5_update(md5_ctx_t *ctx, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    ctx->bitlen += (uint64_t)len * 8u;
    while (len > 0) {
        size_t take = 64 - ctx->buflen;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buflen, p, take);
        ctx->buflen += take;
        p += take;
        len -= take;
        if (ctx->buflen == 64) {
            md5_transform(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
}

static void md5_final_hex(md5_ctx_t *ctx, char out_hex[33]) {
    uint64_t bits = ctx->bitlen;
    uint8_t pad = 0x80;
    md5_update(ctx, &pad, 1);
    uint8_t zero = 0;
    while (ctx->buflen != 56) {
        md5_update(ctx, &zero, 1);
    }
    uint8_t len_bytes[8];
    for (int i = 0; i < 8; i++) {
        len_bytes[i] = (uint8_t)((bits >> (i * 8)) & 0xffu);
    }
    md5_update(ctx, len_bytes, 8);

    uint8_t digest[16];
    for (int i = 0; i < 4; i++) {
        digest[i * 4]     = (uint8_t)(ctx->state[i] & 0xffu);
        digest[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 8) & 0xffu);
        digest[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 16) & 0xffu);
        digest[i * 4 + 3] = (uint8_t)((ctx->state[i] >> 24) & 0xffu);
    }
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        out_hex[i * 2] = hex[(digest[i] >> 4) & 0xf];
        out_hex[i * 2 + 1] = hex[digest[i] & 0xf];
    }
    out_hex[32] = '\0';
}

/* ---------- file / process / logging utilities ---------- */

static void trim_crlf(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r')) {
        s[--len] = '\0';
    }
}

static int read_small_file(const char *path, char *buf, size_t buf_size) {
    if (!buf || buf_size == 0) return -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n;
    do {
        n = read(fd, buf, buf_size - 1);
    } while (n < 0 && errno == EINTR);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    trim_crlf(buf);
    return (int)n;
}

static int write_small_file(const char *path, const char *content) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(content);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, content + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        off += (size_t)n;
    }
    close(fd);
    return 0;
}

static int write_small_file_atomic(const char *path, const char *content) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        return write_small_file(path, content);
    }
    if (write_small_file(tmp, content) != 0) {
        unlink(tmp);
        return write_small_file(path, content);
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return write_small_file(path, content);
    }
    return 0;
}

static void net_sync_log(const sync_config_t *cfg, const char *level, const char *fmt, ...) {
    if (!cfg->run_path[0]) return;
    char log_path[PATH_MAX];
    snprintf(log_path, sizeof(log_path), "%s/run.log", cfg->run_path);
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return;

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[64];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S %Z", &tm);

    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[768];
    int n = snprintf(line, sizeof(line), "[%s] [%s]: %s\n", ts, level, msg);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
        ssize_t ignored = write(fd, line, len);
        (void)ignored;
    }
    close(fd);
}

static void net_sync_audit(const sync_config_t *cfg, const char *fmt, ...) {
    if (!cfg->run_path[0]) return;
    char log_path[PATH_MAX];
    snprintf(log_path, sizeof(log_path), "%s/iptables.log", cfg->run_path);
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) return;

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[64];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S %Z", &tm);

    char msg[384];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[512];
    int n = snprintf(line, sizeof(line), "[%s] [%d] %s\n", ts, (int)getpid(), msg);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
        ssize_t ignored = write(fd, line, len);
        (void)ignored;
    }
    close(fd);
}

static int is_digits_only(const char *s) {
    if (!s || !s[0]) return 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
    }
    return 1;
}

static int proc_is_zombie(const char *pid_str) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%s/stat", pid_str);
    char buf[512];
    if (read_small_file(path, buf, sizeof(buf)) <= 0) return 1;
    char *rparen = strrchr(buf, ')');
    if (!rparen || rparen[1] != ' ' || !rparen[2]) return 1;
    char st = rparen[2];
    return (st == 'Z' || st == 'X' || st == 'x');
}

static int proc_is_alive_and_matches(pid_t pid, const char *tok1, const char *tok2) {
    if (pid <= 0) return 0;
    char pid_str[32];
    snprintf(pid_str, sizeof(pid_str), "%d", (int)pid);
    if (proc_is_zombie(pid_str)) return 0;

    char path[64];
    snprintf(path, sizeof(path), "/proc/%s/cmdline", pid_str);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[512];
    ssize_t n;
    do {
        n = read(fd, buf, sizeof(buf) - 1);
    } while (n < 0 && errno == EINTR);
    close(fd);
    if (n <= 0) return 0;
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\0') buf[i] = ' ';
    }
    buf[n] = '\0';
    if (tok1 && strstr(buf, tok1)) return 1;
    if (tok2 && strstr(buf, tok2)) return 1;
    return 0;
}

static int proc_exists_by_name(const char *name) {
    if (!name || !name[0]) return 0;
    DIR *dir = opendir("/proc");
    if (!dir) return 0;

    int found = 0;
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        if (!is_digits_only(ent->d_name)) continue;
        pid_t pid = (pid_t)atoi(ent->d_name);
        if (pid <= 0) continue;

        char path[64];
        snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char arg0[256];
            ssize_t n;
            do {
                n = read(fd, arg0, sizeof(arg0) - 1);
            } while (n < 0 && errno == EINTR);
            close(fd);
            if (n > 0) {
                arg0[n] = '\0';
                char *base = strrchr(arg0, '/');
                base = base ? base + 1 : arg0;
                if (strcmp(base, name) == 0 && !proc_is_zombie(ent->d_name)) {
                    found = 1;
                    break;
                }
            }
        }

        snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
        char comm[64];
        if (read_small_file(path, comm, sizeof(comm)) > 0 &&
            strcmp(comm, name) == 0 && !proc_is_zombie(ent->d_name)) {
            found = 1;
            break;
        }
    }
    closedir(dir);
    return found;
}

static int proc_exists_matching_argv(const char *exe_base, const char *arg1) {
    if (!exe_base || !exe_base[0]) return 0;
    DIR *dir = opendir("/proc");
    if (!dir) return 0;

    int found = 0;
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        if (!is_digits_only(ent->d_name)) continue;
        char path[64];
        snprintf(path, sizeof(path), "/proc/%s/cmdline", ent->d_name);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        char buf[512];
        ssize_t n;
        do {
            n = read(fd, buf, sizeof(buf) - 1);
        } while (n < 0 && errno == EINTR);
        close(fd);
        if (n <= 0) continue;
        buf[n] = '\0';

        size_t len0 = strnlen(buf, (size_t)n);
        if (len0 == 0) continue;
        const char *base = strrchr(buf, '/');
        base = base ? base + 1 : buf;
        if (strcmp(base, exe_base) != 0) continue;

        if (!arg1 || !arg1[0]) {
            if (!proc_is_zombie(ent->d_name)) {
                found = 1;
                break;
            }
            continue;
        }
        if (len0 + 1 >= (size_t)n) continue;
        const char *a1 = buf + len0 + 1;
        size_t len1 = strnlen(a1, (size_t)n - len0 - 1);
        if (len1 > 0 && strcmp(a1, arg1) == 0 && !proc_is_zombie(ent->d_name)) {
            found = 1;
            break;
        }
    }
    closedir(dir);
    return found;
}

static long long mono_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long read_uptime_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return (long)ts.tv_sec;
    }
    char buf[64];
    if (read_small_file("/proc/uptime", buf, sizeof(buf)) > 0) {
        return strtol(buf, NULL, 10);
    }
    return 9999;
}

/* ---------- direct execv subprocess runner (NEVER invokes /system/bin/sh) ---------- */

static void move_fd_above_stdio(int *fdp) {
    if (!fdp || *fdp < 0 || *fdp > STDERR_FILENO) return;
    int nfd = fcntl(*fdp, F_DUPFD_CLOEXEC, 3);
    if (nfd >= 0) {
        close(*fdp);
        *fdp = nfd;
    }
}

static int run_exec(char *const argv[], const char *stdin_data, size_t stdin_len,
                    char *stdout_buf, size_t stdout_cap, size_t *stdout_len_out) {
    int in_pipe[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };

    if (stdin_data && pipe2(in_pipe, O_CLOEXEC) != 0) return -1;
    if (stdout_buf && stdout_cap > 0 && pipe2(out_pipe, O_CLOEXEC) != 0) {
        if (in_pipe[0] >= 0) close(in_pipe[0]);
        if (in_pipe[1] >= 0) close(in_pipe[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        if (in_pipe[0] >= 0) close(in_pipe[0]);
        if (in_pipe[1] >= 0) close(in_pipe[1]);
        if (out_pipe[0] >= 0) close(out_pipe[0]);
        if (out_pipe[1] >= 0) close(out_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        int in_fd = in_pipe[0];
        int out_fd = out_pipe[1];
        if (in_pipe[1] >= 0) close(in_pipe[1]);
        if (out_pipe[0] >= 0) close(out_pipe[0]);

        move_fd_above_stdio(&in_fd);
        move_fd_above_stdio(&out_fd);

        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        move_fd_above_stdio(&devnull);

        if (in_fd >= 0) {
            dup2(in_fd, STDIN_FILENO);
        } else if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
        }
        if (out_fd >= 0) {
            dup2(out_fd, STDOUT_FILENO);
        } else if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
        }
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
        }

        if (in_fd > STDERR_FILENO) close(in_fd);
        if (out_fd > STDERR_FILENO) close(out_fd);
        if (devnull > STDERR_FILENO) close(devnull);

        execv(argv[0], argv);
        _exit(127);
    }

    if (in_pipe[0] >= 0) close(in_pipe[0]);
    if (out_pipe[1] >= 0) close(out_pipe[1]);

    if (stdin_data && in_pipe[1] >= 0) {
        struct sigaction sa_ign, sa_old;
        memset(&sa_ign, 0, sizeof(sa_ign));
        sa_ign.sa_handler = SIG_IGN;
        int sig_saved = (sigaction(SIGPIPE, &sa_ign, &sa_old) == 0);

        size_t off = 0;
        while (off < stdin_len) {
            ssize_t n = write(in_pipe[1], stdin_data + off, stdin_len - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            off += (size_t)n;
        }
        close(in_pipe[1]);
        if (sig_saved) sigaction(SIGPIPE, &sa_old, NULL);
    }

    size_t got = 0;
    if (stdout_buf && stdout_cap > 0 && out_pipe[0] >= 0) {
        char discard[1024];
        for (;;) {
            if (got + 1 < stdout_cap) {
                ssize_t n = read(out_pipe[0], stdout_buf + got, stdout_cap - 1 - got);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (n == 0) break;
                got += (size_t)n;
            } else {
                ssize_t n = read(out_pipe[0], discard, sizeof(discard));
                if (n < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (n == 0) break;
            }
        }
        stdout_buf[got] = '\0';
        close(out_pipe[0]);
    }
    if (stdout_len_out) *stdout_len_out = got;

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

typedef void (*stream_line_cb_t)(const char *line, void *ctx);

static int run_exec_stream_lines(char *const argv[], stream_line_cb_t cb, void *ctx) {
    int out_pipe[2] = { -1, -1 };
    if (pipe2(out_pipe, O_CLOEXEC) != 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }

    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        int out_fd = out_pipe[1];
        close(out_pipe[0]);
        move_fd_above_stdio(&out_fd);

        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        move_fd_above_stdio(&devnull);

        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        dup2(out_fd, STDOUT_FILENO);

        if (out_fd > STDERR_FILENO) close(out_fd);
        if (devnull > STDERR_FILENO) close(devnull);

        execv(argv[0], argv);
        _exit(127);
    }

    close(out_pipe[1]);
    FILE *f = fdopen(out_pipe[0], "r");
    if (f) {
        char *line = NULL;
        size_t cap = 0;
        while (getline(&line, &cap, f) > 0) {
            if (cb) cb(line, ctx);
        }
        free(line);
        fclose(f);
    } else {
        close(out_pipe[0]);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static int run_exec_status(char *const argv[]) {
    return run_exec(argv, NULL, 0, NULL, 0, NULL);
}

/* ---------- box.config parser ---------- */

static void parse_scalar_line(const char *line, const char *key,
                              const char *box_path, char *out, size_t out_size) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t key_len = strlen(key);
    if (strncmp(p, key, key_len) != 0 || p[key_len] != '=') return;
    p += key_len + 1;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '(') return;

    char value[PATH_MAX];
    size_t n = 0;
    char quote = 0;
    if (*p == '"' || *p == '\'') quote = *p++;
    while (*p && n < sizeof(value) - 1) {
        if (quote) {
            if (*p == quote) break;
        } else if (*p == '#' || *p == '\r' || *p == '\n') {
            break;
        }
        value[n++] = *p++;
    }
    while (n > 0 && (value[n - 1] == ' ' || value[n - 1] == '\t' || value[n - 1] == '\r')) n--;
    value[n] = '\0';

    const char *box_var = "${box_path}";
    size_t box_var_len = strlen(box_var);
    const char *box_var2 = "$box_path";
    size_t box_var2_len = strlen(box_var2);
    if (strncmp(value, box_var, box_var_len) == 0) {
        snprintf(out, out_size, "%s%s", box_path, value + box_var_len);
    } else if (strncmp(value, box_var2, box_var2_len) == 0 &&
               (value[box_var2_len] == '\0' || value[box_var2_len] == '/')) {
        snprintf(out, out_size, "%s%s", box_path, value + box_var2_len);
    } else {
        snprintf(out, out_size, "%s", value);
    }
}

static void parse_array_line(const char *line, const char *key,
                             char out[MAX_LIST_ITEMS][MAX_ITEM_LEN], size_t *count_out) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t key_len = strlen(key);
    if (strncmp(p, key, key_len) != 0 || p[key_len] != '=') return;
    p += key_len + 1;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '(') return;
    p++;

    *count_out = 0;
    while (*p && *p != ')' && *p != '\r' && *p != '\n') {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == ')' || *p == '\0' || *p == '#') break;

        char item[MAX_ITEM_LEN];
        size_t n = 0;
        char quote = 0;
        if (*p == '"' || *p == '\'') quote = *p++;
        while (*p && *p != '\r' && *p != '\n') {
            if (quote) {
                if (*p == quote) {
                    p++;
                    break;
                }
            } else if (*p == ' ' || *p == '\t' || *p == ')') {
                break;
            }
            if (n < sizeof(item) - 1) item[n++] = *p;
            p++;
        }
        item[n] = '\0';
        if (n > 0 && *count_out < MAX_LIST_ITEMS) {
            snprintf(out[*count_out], MAX_ITEM_LEN, "%s", item);
            (*count_out)++;
        }
    }
}

static void config_init_defaults(sync_config_t *cfg, const char *scripts_dir) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->scripts_dir, sizeof(cfg->scripts_dir), "%s",
             (scripts_dir && scripts_dir[0]) ? scripts_dir : "/data/adb/box_bll/scripts");
    snprintf(cfg->box_path, sizeof(cfg->box_path), "/data/adb/box_bll");
    snprintf(cfg->run_path, sizeof(cfg->run_path), "/data/adb/box_bll/run");
    snprintf(cfg->state_dir, sizeof(cfg->state_dir), "/dev/.surfing");
    snprintf(cfg->bin_name, sizeof(cfg->bin_name), "clash");
    snprintf(cfg->ipv6, sizeof(cfg->ipv6), "enable");
    snprintf(cfg->proxy_method, sizeof(cfg->proxy_method), "TPROXY");
    snprintf(cfg->proxy_mode, sizeof(cfg->proxy_mode), "blacklist");
    snprintf(cfg->tproxy_port, sizeof(cfg->tproxy_port), "1536");
    snprintf(cfg->redir_port, sizeof(cfg->redir_port), "7891");
    snprintf(cfg->clash_dns_port, sizeof(cfg->clash_dns_port), "1053");
    snprintf(cfg->fake_ip_range6, sizeof(cfg->fake_ip_range6), "fdfe:dcba:9876::/64");
    snprintf(cfg->tun_device, sizeof(cfg->tun_device), "Meta");
    cfg->mihomo_dns_forward = 1;
    cfg->enable_ap_proxy = 1;
    cfg->enable_network_service_control = 0;
}

static void load_sync_config(sync_config_t *cfg, const char *scripts_dir) {
    config_init_defaults(cfg, scripts_dir);

    char config_path[PATH_MAX];
    snprintf(config_path, sizeof(config_path), "%s/box.config", cfg->scripts_dir);
    FILE *f = fopen(config_path, "r");
    if (!f) return;

    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        parse_scalar_line(line, "box_path", cfg->box_path, cfg->box_path, sizeof(cfg->box_path));
    }
    snprintf(cfg->run_path, sizeof(cfg->run_path), "%s/run", cfg->box_path);

    rewind(f);
    while (getline(&line, &cap, f) > 0) {
        char bool_val[32];
        parse_scalar_line(line, "run_path", cfg->box_path, cfg->run_path, sizeof(cfg->run_path));
        parse_scalar_line(line, "state_dir", cfg->box_path, cfg->state_dir, sizeof(cfg->state_dir));
        parse_scalar_line(line, "bin_name", cfg->box_path, cfg->bin_name, sizeof(cfg->bin_name));
        parse_scalar_line(line, "ipv6", cfg->box_path, cfg->ipv6, sizeof(cfg->ipv6));
        parse_scalar_line(line, "proxy_method", cfg->box_path, cfg->proxy_method, sizeof(cfg->proxy_method));
        parse_scalar_line(line, "proxy_mode", cfg->box_path, cfg->proxy_mode, sizeof(cfg->proxy_mode));
        parse_scalar_line(line, "tproxy_port", cfg->box_path, cfg->tproxy_port, sizeof(cfg->tproxy_port));
        parse_scalar_line(line, "redir_port", cfg->box_path, cfg->redir_port, sizeof(cfg->redir_port));
        parse_scalar_line(line, "clash_dns_port", cfg->box_path, cfg->clash_dns_port, sizeof(cfg->clash_dns_port));
        parse_scalar_line(line, "fake_ip_range6", cfg->box_path, cfg->fake_ip_range6, sizeof(cfg->fake_ip_range6));
        parse_scalar_line(line, "tun_device", cfg->box_path, cfg->tun_device, sizeof(cfg->tun_device));

        bool_val[0] = '\0';
        parse_scalar_line(line, "mihomo_dns_forward", cfg->box_path, bool_val, sizeof(bool_val));
        if (bool_val[0]) cfg->mihomo_dns_forward = (strcmp(bool_val, "true") == 0);

        bool_val[0] = '\0';
        parse_scalar_line(line, "enable_ap_proxy", cfg->box_path, bool_val, sizeof(bool_val));
        if (bool_val[0]) cfg->enable_ap_proxy = (strcmp(bool_val, "true") == 0);

        bool_val[0] = '\0';
        parse_scalar_line(line, "enable_network_service_control", cfg->box_path, bool_val, sizeof(bool_val));
        if (bool_val[0]) cfg->enable_network_service_control = (strcmp(bool_val, "true") == 0);

        parse_array_line(line, "ap_list", cfg->ap_list, &cfg->ap_count);
        parse_array_line(line, "ipv6_disable_exclude", cfg->ipv6_exclude, &cfg->ipv6_exclude_count);
    }
    free(line);
    fclose(f);

    if (!cfg->box_path[0]) snprintf(cfg->box_path, sizeof(cfg->box_path), "/data/adb/box_bll");
    if (!cfg->run_path[0]) snprintf(cfg->run_path, sizeof(cfg->run_path), "%s/run", cfg->box_path);
    if (!cfg->state_dir[0]) snprintf(cfg->state_dir, sizeof(cfg->state_dir), "/dev/.surfing");
    if (!cfg->bin_name[0]) snprintf(cfg->bin_name, sizeof(cfg->bin_name), "clash");
    if (!cfg->ipv6[0]) snprintf(cfg->ipv6, sizeof(cfg->ipv6), "enable");
    if (!cfg->proxy_method[0]) snprintf(cfg->proxy_method, sizeof(cfg->proxy_method), "TPROXY");
    if (!cfg->proxy_mode[0]) snprintf(cfg->proxy_mode, sizeof(cfg->proxy_mode), "blacklist");
    if (!cfg->tproxy_port[0]) snprintf(cfg->tproxy_port, sizeof(cfg->tproxy_port), "1536");
    if (!cfg->redir_port[0]) snprintf(cfg->redir_port, sizeof(cfg->redir_port), "7891");
    if (!cfg->clash_dns_port[0]) snprintf(cfg->clash_dns_port, sizeof(cfg->clash_dns_port), "1053");
    if (!cfg->fake_ip_range6[0]) snprintf(cfg->fake_ip_range6, sizeof(cfg->fake_ip_range6), "fdfe:dcba:9876::/64");
    if (!cfg->tun_device[0]) snprintf(cfg->tun_device, sizeof(cfg->tun_device), "Meta");
}

/* ---------- iptables.lock.d (shared with box.iptables) ---------- */

static void remove_lockdir(const char *lockdir) {
    char pid_file[PATH_MAX];
    snprintf(pid_file, sizeof(pid_file), "%s/pid", lockdir);
    unlink(pid_file);
    rmdir(lockdir);
}

static int iptables_lock_acquire(const sync_config_t *cfg, int timeout_sec) {
    char lockdir[PATH_MAX];
    char pid_file[PATH_MAX];
    snprintf(lockdir, sizeof(lockdir), "%s/iptables.lock.d", cfg->state_dir);
    snprintf(pid_file, sizeof(pid_file), "%s/pid", lockdir);

    int waited = 0;
    while (mkdir(lockdir, 0700) != 0) {
        if (errno != EEXIST) return -1;
        char owner_buf[32];
        if (read_small_file(pid_file, owner_buf, sizeof(owner_buf)) > 0) {
            pid_t owner = (pid_t)atoi(owner_buf);
            if (!proc_is_alive_and_matches(owner, "box.iptables", "box_monitor")) {
                remove_lockdir(lockdir);
                continue;
            }
        } else if (waited >= 2) {
            remove_lockdir(lockdir);
            continue;
        }
        if (timeout_sec <= 0 || waited >= timeout_sec) {
            return -1;
        }
        struct timespec req = { .tv_sec = 1, .tv_nsec = 0 };
        while (nanosleep(&req, &req) < 0 && errno == EINTR) {}
        waited++;
    }

    char self_pid[32];
    snprintf(self_pid, sizeof(self_pid), "%d\n", (int)getpid());
    write_small_file(pid_file, self_pid);
    return 0;
}

static void iptables_lock_release(const sync_config_t *cfg) {
    char lockdir[PATH_MAX];
    char pid_file[PATH_MAX];
    snprintf(lockdir, sizeof(lockdir), "%s/iptables.lock.d", cfg->state_dir);
    snprintf(pid_file, sizeof(pid_file), "%s/pid", lockdir);

    char owner_buf[32];
    if (read_small_file(pid_file, owner_buf, sizeof(owner_buf)) > 0) {
        if (atoi(owner_buf) == (int)getpid()) {
            remove_lockdir(lockdir);
        }
    }
}

/* ---------- Netlink RTM_GETADDR local address enumeration ---------- */

static int vec_push_str64(char (**arr)[64], size_t *cnt, size_t *cap, const char *val, int unique) {
    if (unique) {
        for (size_t i = 0; i < *cnt; i++) {
            if (strcmp((*arr)[i], val) == 0) return 0;
        }
    }
    if (*cnt >= MAX_ADDRS_LIMIT) return -1;
    if (*cnt == *cap) {
        size_t new_cap = *cap ? (*cap * 2) : 64;
        if (new_cap > MAX_ADDRS_LIMIT) new_cap = MAX_ADDRS_LIMIT;
        char (*p)[64] = realloc(*arr, new_cap * sizeof(*p));
        if (!p) return -1;
        *arr = p;
        *cap = new_cap;
    }
    snprintf((*arr)[*cnt], 64, "%s", val);
    (*cnt)++;
    return 0;
}

static void add_unique_iface(char arr[MAX_IFACES][IFNAMSIZ], size_t *cnt, const char *ifname) {
    if (!ifname || !ifname[0]) return;
    for (size_t i = 0; i < *cnt; i++) {
        if (strcmp(arr[i], ifname) == 0) return;
    }
    if (*cnt < MAX_IFACES) {
        snprintf(arr[*cnt], IFNAMSIZ, "%s", ifname);
        (*cnt)++;
    }
}

static int iface_in_list(char arr[MAX_IFACES][IFNAMSIZ], size_t cnt, const char *ifname) {
    for (size_t i = 0; i < cnt; i++) {
        if (strcmp(arr[i], ifname) == 0) return 1;
    }
    return 0;
}

static int cmp_str64(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

static int collect_netlink_addrs(addr_snapshot_t *snap) {
    for (int attempt = 0; attempt < 3; attempt++) {
        snap_reset(snap);

        int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
        if (fd < 0) return -1;

        struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        struct sockaddr_nl sa;
        memset(&sa, 0, sizeof(sa));
        sa.nl_family = AF_NETLINK;
        if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
            close(fd);
            return -1;
        }

        uint32_t req_seq = (uint32_t)(attempt + 1);
        struct {
            struct nlmsghdr nlh;
            struct ifaddrmsg ifa;
        } req;
        memset(&req, 0, sizeof(req));
        req.nlh.nlmsg_len = NLMSG_LENGTH(sizeof(req.ifa));
        req.nlh.nlmsg_type = RTM_GETADDR;
        req.nlh.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
        req.nlh.nlmsg_seq = req_seq;
        req.ifa.ifa_family = AF_UNSPEC;

        if (send(fd, &req, req.nlh.nlmsg_len, 0) < 0) {
            close(fd);
            return -1;
        }

        _Alignas(struct nlmsghdr) char buf[32768];
        int done = 0;
        int failed = 0;
        int dump_intr = 0;
        while (!done && !failed) {
            ssize_t n = recv(fd, buf, sizeof(buf), 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                failed = 1;
                break;
            }
            if (n == 0) {
                failed = 1;
                break;
            }

            int remaining = (int)n;
            struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
            while (NLMSG_OK(nlh, (unsigned int)remaining)) {
                if (nlh->nlmsg_seq != req_seq) {
                    nlh = NLMSG_NEXT(nlh, remaining);
                    continue;
                }
                if (nlh->nlmsg_flags & NLM_F_DUMP_INTR) {
                    dump_intr = 1;
                }
                if (nlh->nlmsg_type == NLMSG_DONE) {
                    done = 1;
                    break;
                }
                if (nlh->nlmsg_type == NLMSG_ERROR) {
                    if (nlh->nlmsg_len >= NLMSG_LENGTH(sizeof(struct nlmsgerr))) {
                        const struct nlmsgerr *err = NLMSG_DATA(nlh);
                        if (err->error != 0) failed = 1;
                    } else {
                        failed = 1;
                    }
                    done = 1;
                    break;
                }
                if (nlh->nlmsg_type == RTM_NEWADDR &&
                    nlh->nlmsg_len >= NLMSG_LENGTH(sizeof(struct ifaddrmsg))) {
                    const struct ifaddrmsg *ifa = NLMSG_DATA(nlh);
                    if (ifa->ifa_family == AF_INET || ifa->ifa_family == AF_INET6) {
                        int attrlen = (int)IFA_PAYLOAD(nlh);
                        const void *raw_addr = NULL;
                        const void *fallback_addr = NULL;
                        int need = (ifa->ifa_family == AF_INET) ? 4 : 16;

                        for (const struct rtattr *rta = IFA_RTA(ifa);
                             RTA_OK(rta, attrlen);
                             rta = RTA_NEXT(rta, attrlen)) {
                            if (rta->rta_type == IFA_LOCAL && (int)RTA_PAYLOAD(rta) >= need) {
                                raw_addr = RTA_DATA(rta);
                                break;
                            }
                            if (rta->rta_type == IFA_ADDRESS && (int)RTA_PAYLOAD(rta) >= need && !fallback_addr) {
                                fallback_addr = RTA_DATA(rta);
                            }
                        }
                        if (!raw_addr) raw_addr = fallback_addr;

                        if (raw_addr) {
                            char ip_str[INET6_ADDRSTRLEN];
                            if (inet_ntop(ifa->ifa_family, raw_addr, ip_str, sizeof(ip_str))) {
                                char cidr[64];
                                snprintf(cidr, sizeof(cidr), "%s/%u", ip_str, (unsigned)ifa->ifa_prefixlen);
                                if (vec_push_str64(&snap->all, &snap->all_count, &snap->all_cap, cidr, 0) != 0) {
                                    failed = 1;
                                    break;
                                }

                                char ifname[IFNAMSIZ];
                                if (!if_indextoname(ifa->ifa_index, ifname)) {
                                    ifname[0] = '\0';
                                }

                                if (ifa->ifa_family == AF_INET) {
                                    struct in_addr in;
                                    memcpy(&in, raw_addr, sizeof(in));
                                    if (ifa->ifa_scope == RT_SCOPE_UNIVERSE && ifname[0]) {
                                        add_unique_iface(snap->global_v4_ifaces, &snap->global_v4_iface_count, ifname);
                                    }
                                    if ((ntohl(in.s_addr) >> 24) != 127) {
                                        if (vec_push_str64(&snap->v4, &snap->v4_count, &snap->v4_cap, cidr, 1) != 0) {
                                            failed = 1;
                                            break;
                                        }
                                    }
                                } else {
                                    struct in6_addr in6;
                                    memcpy(&in6, raw_addr, sizeof(in6));
                                    if (ifa->ifa_scope == RT_SCOPE_UNIVERSE && ifname[0]) {
                                        add_unique_iface(snap->global_v6_ifaces, &snap->global_v6_iface_count, ifname);
                                    }
                                    if (!IN6_IS_ADDR_LINKLOCAL(&in6) && !IN6_IS_ADDR_LOOPBACK(&in6)) {
                                        if (vec_push_str64(&snap->v6, &snap->v6_count, &snap->v6_cap, cidr, 1) != 0) {
                                            failed = 1;
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                nlh = NLMSG_NEXT(nlh, remaining);
            }
        }

        close(fd);
        if (!failed && done && !dump_intr) return 0;
        if (failed && !dump_intr) return -1;
    }

    snap_reset(snap);
    return -1;
}

static void compute_addr_signature(addr_snapshot_t *snap, char sig_out[33]) {
    if (snap->all_count > 1) {
        qsort(snap->all, snap->all_count, sizeof(snap->all[0]), cmp_str64);
    }
    md5_ctx_t ctx;
    md5_init(&ctx);
    for (size_t i = 0; i < snap->all_count; i++) {
        md5_update(&ctx, snap->all[i], strlen(snap->all[i]));
        md5_update(&ctx, "\n", 1);
    }
    md5_final_hex(&ctx, sig_out);
}

/* ---------- native sync_local_ips (iptables-restore + fallback iptables) ---------- */

static int chain_exists(const char *ipt_bin, const char *table, const char *chain) {
    char *argv[] = { (char *)ipt_bin, "-w", "5", "-t", (char *)table, "-L", (char *)chain, "-n", NULL };
    return run_exec_status(argv) == 0;
}

static int sync_local_ips_restore(const addr_snapshot_t *snap, int *any_synced_out) {
    int v4_mangle = chain_exists(SYS_IPTABLES, "mangle", "LOCAL_IP_V4");
    int v4_nat = chain_exists(SYS_IPTABLES, "nat", "LOCAL_IP_V4");
    int v6_mangle = chain_exists(SYS_IP6TABLES, "mangle", "LOCAL_IP_V6");
    if (any_synced_out) *any_synced_out = (v4_mangle || v4_nat || v6_mangle);

    if (v4_mangle || v4_nat) {
        strbuf_t sb;
        sb_init(&sb);
        int ok = 1;
        if (v4_mangle) {
            if (sb_appendf(&sb, "*mangle\n:LOCAL_IP_V4 - [0:0]\n") != 0) ok = 0;
            for (size_t i = 0; ok && i < snap->v4_count; i++) {
                if (sb_appendf(&sb, "-A LOCAL_IP_V4 -d %s -j ACCEPT\n", snap->v4[i]) != 0) ok = 0;
            }
            if (ok && sb_appendf(&sb, "COMMIT\n") != 0) ok = 0;
        }
        if (ok && v4_nat) {
            if (sb_appendf(&sb, "*nat\n:LOCAL_IP_V4 - [0:0]\n") != 0) ok = 0;
            for (size_t i = 0; ok && i < snap->v4_count; i++) {
                if (sb_appendf(&sb, "-A LOCAL_IP_V4 -d %s -j ACCEPT\n", snap->v4[i]) != 0) ok = 0;
            }
            if (ok && sb_appendf(&sb, "COMMIT\n") != 0) ok = 0;
        }
        if (!ok) {
            sb_free(&sb);
            return -1;
        }
        char *argv[] = { SYS_IPTABLES_RESTORE, "--noflush", "--wait", NULL };
        int rc = run_exec(argv, sb.data, sb.len, NULL, 0, NULL);
        sb_free(&sb);
        if (rc != 0) return -1;
    }

    if (v6_mangle) {
        if (access(SYS_IP6TABLES_RESTORE, X_OK) != 0) return -1;
        strbuf_t sb;
        sb_init(&sb);
        int ok = (sb_appendf(&sb, "*mangle\n:LOCAL_IP_V6 - [0:0]\n") == 0);
        for (size_t i = 0; ok && i < snap->v6_count; i++) {
            if (sb_appendf(&sb, "-A LOCAL_IP_V6 -d %s -p udp ! --dport 53 -j ACCEPT\n", snap->v6[i]) != 0 ||
                sb_appendf(&sb, "-A LOCAL_IP_V6 -d %s ! -p udp -j ACCEPT\n", snap->v6[i]) != 0) {
                ok = 0;
            }
        }
        if (ok && sb_appendf(&sb, "COMMIT\n") != 0) ok = 0;
        if (!ok) {
            sb_free(&sb);
            return -1;
        }
        char *argv[] = { SYS_IP6TABLES_RESTORE, "--noflush", "--wait", NULL };
        int rc = run_exec(argv, sb.data, sb.len, NULL, 0, NULL);
        sb_free(&sb);
        if (rc != 0) return -1;
    }

    return 0;
}

static int sync_local_ips_legacy(const sync_config_t *cfg, const addr_snapshot_t *snap) {
    int failed = 0;
    int any_synced = 0;
    const char *v4_tables[2] = { "mangle", "nat" };
    for (size_t t = 0; t < 2; t++) {
        if (!chain_exists(SYS_IPTABLES, v4_tables[t], "LOCAL_IP_V4")) continue;
        any_synced = 1;
        char *flush_argv[] = { SYS_IPTABLES, "-w", "100", "-t", (char *)v4_tables[t], "-F", "LOCAL_IP_V4", NULL };
        if (run_exec_status(flush_argv) != 0) failed = 1;
        for (size_t i = 0; i < snap->v4_count; i++) {
            char *add_argv[] = {
                SYS_IPTABLES, "-w", "100", "-t", (char *)v4_tables[t],
                "-A", "LOCAL_IP_V4", "-d", (char *)snap->v4[i], "-j", "ACCEPT", NULL
            };
            if (run_exec_status(add_argv) != 0) failed = 1;
        }
    }

    if (chain_exists(SYS_IP6TABLES, "mangle", "LOCAL_IP_V6")) {
        any_synced = 1;
        char *flush_argv[] = { SYS_IP6TABLES, "-w", "100", "-t", "mangle", "-F", "LOCAL_IP_V6", NULL };
        if (run_exec_status(flush_argv) != 0) failed = 1;
        for (size_t i = 0; i < snap->v6_count; i++) {
            char *add1[] = {
                SYS_IP6TABLES, "-w", "100", "-t", "mangle",
                "-A", "LOCAL_IP_V6", "-d", (char *)snap->v6[i],
                "-p", "udp", "!", "--dport", "53", "-j", "ACCEPT", NULL
            };
            char *add2[] = {
                SYS_IP6TABLES, "-w", "100", "-t", "mangle",
                "-A", "LOCAL_IP_V6", "-d", (char *)snap->v6[i],
                "!", "-p", "udp", "-j", "ACCEPT", NULL
            };
            if (run_exec_status(add1) != 0) failed = 1;
            if (run_exec_status(add2) != 0) failed = 1;
        }
    }

    if (failed) return -1;
    if (any_synced) {
        net_sync_log(cfg, "Info", "Dynamic address sync succeeded, IPv4 count %zu, IPv6 count %zu.",
                     snap->v4_count, snap->v6_count);
    }
    return 0;
}

static int sync_local_ips(const sync_config_t *cfg, const addr_snapshot_t *snap) {
    if (iptables_lock_acquire(cfg, 5) != 0) {
        net_sync_log(cfg, "Warn", "Firewall rule lock wait timed out, skipping sync-local-ips, PID %d.",
                     (int)getpid());
        net_sync_audit(cfg, "skip-busy sync-local-ips pid=%d", (int)getpid());
        return 75;
    }

    const char *legacy_env = getenv("BOX_IPTABLES_LEGACY");
    int use_legacy = (legacy_env && strcmp(legacy_env, "1") == 0) ||
                     (access(SYS_IPTABLES_RESTORE, X_OK) != 0);

    int rc = 0;
    int any_synced = 0;
    if (use_legacy) {
        rc = sync_local_ips_legacy(cfg, snap);
    } else if (sync_local_ips_restore(snap, &any_synced) == 0) {
        if (any_synced) {
            net_sync_log(cfg, "Info", "Dynamic address sync succeeded, IPv4 count %zu, IPv6 count %zu.",
                         snap->v4_count, snap->v6_count);
        }
        rc = 0;
    } else {
        net_sync_log(cfg, "Warn", "Batch local address sync failed, falling back to per-address mode.");
        rc = sync_local_ips_legacy(cfg, snap);
    }

    iptables_lock_release(cfg);
    return rc;
}

/* ---------- native HTTP DELETE /connections to Clash controller ---------- */

static void parse_yaml_scalar_value(const char *src, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = '\0';
    while (*src == ' ' || *src == '\t') src++;

    size_t n = 0;
    if (*src == '"' || *src == '\'') {
        char quote = *src++;
        while (*src && *src != '\r' && *src != '\n') {
            if (quote == '"' && *src == '\\' && src[1] != '\0' && src[1] != '\r' && src[1] != '\n') {
                src++;
                if (n < out_size - 1) out[n++] = *src;
                src++;
                continue;
            }
            if (quote == '\'' && *src == '\'' && src[1] == '\'') {
                if (n < out_size - 1) out[n++] = '\'';
                src += 2;
                continue;
            }
            if (*src == quote) break;
            if (n < out_size - 1) out[n++] = *src;
            src++;
        }
        out[n] = '\0';
        return;
    }

    while (*src && *src != '\r' && *src != '\n' && *src != '#') {
        if (n < out_size - 1) out[n++] = *src;
        src++;
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
    out[n] = '\0';
}

static int parse_controller_endpoint(const char *val, int *port_out, int *ipv6_mode_out) {
    /* ipv6_mode_out: 0 = IPv4 127.0.0.1, 1 = IPv6 ::1 only, 2 = IPv6 wildcard [::] (try ::1 then 127.0.0.1) */
    if (!val || !val[0]) return -1;
    int ipv6_mode = 0;
    const char *port_str = NULL;

    if (val[0] == '[') {
        const char *rb = strchr(val + 1, ']');
        if (!rb || rb[1] != ':') return -1;
        size_t hlen = (size_t)(rb - (val + 1));
        if (hlen == 2 && memcmp(val + 1, "::", 2) == 0) {
            ipv6_mode = 2;
        } else if (hlen == 3 && memcmp(val + 1, "::1", 3) == 0) {
            ipv6_mode = 1;
        } else {
            ipv6_mode = 2;
        }
        port_str = rb + 2;
    } else {
        const char *colon = strrchr(val, ':');
        port_str = colon ? colon + 1 : val;
    }

    if (!port_str || !port_str[0]) return -1;
    for (const char *p = port_str; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
    }
    char *end = NULL;
    long port = strtol(port_str, &end, 10);
    if (!end || *end != '\0' || port < 1 || port > 65535) return -1;

    *port_out = (int)port;
    *ipv6_mode_out = ipv6_mode;
    return 0;
}

static int parse_clash_controller(const sync_config_t *cfg, int *port_out,
                                  int *ipv6_mode_out,
                                  char *secret_out, size_t secret_size) {
    *port_out = 0;
    *ipv6_mode_out = 0;
    secret_out[0] = '\0';

    char yaml_path[PATH_MAX];
    snprintf(yaml_path, sizeof(yaml_path), "%s/clash/config.yaml", cfg->box_path);
    FILE *f = fopen(yaml_path, "r");
    if (!f && strcmp(cfg->bin_name, "clash") != 0) {
        snprintf(yaml_path, sizeof(yaml_path), "%s/%s/config.yaml", cfg->box_path, cfg->bin_name);
        f = fopen(yaml_path, "r");
    }
    if (!f) return -1;

    char *line = NULL;
    size_t cap = 0;
    int got_top_port = 0;
    int got_any_port = 0;
    int fallback_port = 0;
    int fallback_ipv6_mode = 0;
    int got_top_secret = 0;
    int got_any_secret = 0;
    char fallback_secret[512] = {0};

    while (getline(&line, &cap, f) > 0) {
        int indented = (line[0] == ' ' || line[0] == '\t');
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\0' || *p == '\r' || *p == '\n') continue;

        if (!got_top_port && strncmp(p, "external-controller:", 20) == 0) {
            char val[160];
            parse_yaml_scalar_value(p + 20, val, sizeof(val));
            int port = 0, v6m = 0;
            if (parse_controller_endpoint(val, &port, &v6m) == 0) {
                if (!indented) {
                    *port_out = port;
                    *ipv6_mode_out = v6m;
                    got_top_port = 1;
                } else if (!got_any_port) {
                    fallback_port = port;
                    fallback_ipv6_mode = v6m;
                    got_any_port = 1;
                }
            }
        } else if (!got_top_secret && strncmp(p, "secret:", 7) == 0) {
            if (!indented) {
                parse_yaml_scalar_value(p + 7, secret_out, secret_size);
                got_top_secret = 1;
            } else if (!got_any_secret) {
                parse_yaml_scalar_value(p + 7, fallback_secret, sizeof(fallback_secret));
                got_any_secret = 1;
            }
        }
        if (got_top_port && got_top_secret) break;
    }

    if (!got_top_port && got_any_port) {
        *port_out = fallback_port;
        *ipv6_mode_out = fallback_ipv6_mode;
        if (!got_top_secret && got_any_secret) {
            snprintf(secret_out, secret_size, "%s", fallback_secret);
        }
    }

    free(line);
    fclose(f);
    return (*port_out > 0) ? 0 : -1;
}

static int poll_until(int fd, short events, long long deadline_ms) {
    for (;;) {
        long long rem = deadline_ms - mono_now_ms();
        if (rem <= 0) return 0;
        if (rem > INT_MAX) rem = INT_MAX;
        struct pollfd pfd = { .fd = fd, .events = events, .revents = 0 };
        int rc = poll(&pfd, 1, (int)rem);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        return rc;
    }
}

static int http_delete_connections_once(int port, int use_ipv6, const char *secret) {
    if (port <= 0 || port > 65535) return -1;

    int family = use_ipv6 ? AF_INET6 : AF_INET;
    int sock = socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;

    int rc;
    if (use_ipv6) {
        struct sockaddr_in6 addr6;
        memset(&addr6, 0, sizeof(addr6));
        addr6.sin6_family = AF_INET6;
        addr6.sin6_port = htons((uint16_t)port);
        addr6.sin6_addr = in6addr_loopback;
        rc = connect(sock, (struct sockaddr *)&addr6, sizeof(addr6));
    } else {
        struct sockaddr_in addr4;
        memset(&addr4, 0, sizeof(addr4));
        addr4.sin_family = AF_INET;
        addr4.sin_port = htons((uint16_t)port);
        addr4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        rc = connect(sock, (struct sockaddr *)&addr4, sizeof(addr4));
    }

    if (rc < 0) {
        if (errno != EINPROGRESS) {
            close(sock);
            return -1;
        }
        if (poll_until(sock, POLLOUT, mono_now_ms() + 2000) <= 0) {
            close(sock);
            return -1;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0 || so_err != 0) {
            close(sock);
            return -1;
        }
    }

    const char *host_hdr = use_ipv6 ? "[::1]" : "127.0.0.1";
    char req[1024];
    int req_len;
    if (secret && secret[0]) {
        req_len = snprintf(req, sizeof(req),
                           "DELETE /connections HTTP/1.1\r\n"
                           "Host: %s:%d\r\n"
                           "Authorization: Bearer %s\r\n"
                           "Connection: close\r\n\r\n",
                           host_hdr, port, secret);
    } else {
        req_len = snprintf(req, sizeof(req),
                           "DELETE /connections HTTP/1.1\r\n"
                           "Host: %s:%d\r\n"
                           "Connection: close\r\n\r\n",
                           host_hdr, port);
    }
    if (req_len <= 0 || (size_t)req_len >= sizeof(req)) {
        close(sock);
        return -1;
    }

    long long send_deadline = mono_now_ms() + 2000;
    size_t sent = 0;
    while (sent < (size_t)req_len) {
        if (poll_until(sock, POLLOUT, send_deadline) <= 0) {
            close(sock);
            return -1;
        }
        ssize_t n = send(sock, req + sent, (size_t)req_len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            close(sock);
            return -1;
        }
        if (n == 0) break;
        sent += (size_t)n;
    }

    /* Briefly drain response header/body so Clash completes the DELETE cleanly. */
    char resp[512];
    long long recv_deadline = mono_now_ms() + 1500;
    size_t drained = 0;
    while (drained < 4096) {
        if (poll_until(sock, POLLIN, recv_deadline) <= 0) break;
        ssize_t n = recv(sock, resp, sizeof(resp), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            break;
        }
        if (n == 0) break;
        drained += (size_t)n;
    }
    close(sock);
    return 0;
}

static void http_delete_connections(int port, int ipv6_mode, const char *secret) {
    if (ipv6_mode == 1) {
        http_delete_connections_once(port, 1, secret);
    } else if (ipv6_mode == 2) {
        if (http_delete_connections_once(port, 1, secret) != 0) {
            http_delete_connections_once(port, 0, secret);
        }
    } else {
        http_delete_connections_once(port, 0, secret);
    }
}

static void clear_links(const sync_config_t *cfg) {
    char flag_path[PATH_MAX];
    snprintf(flag_path, sizeof(flag_path), "%s/boot_stable.flag", cfg->state_dir);
    if (access(flag_path, F_OK) != 0) return;

    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/linkclear.lock", cfg->state_dir);

    time_t now = time(NULL);
    char last_buf[32];
    if (read_small_file(lock_path, last_buf, sizeof(last_buf)) > 0) {
        long long last = strtoll(last_buf, NULL, 10);
        if (last <= (long long)now && (long long)now - last < 15) return;
    }

    char now_buf[32];
    snprintf(now_buf, sizeof(now_buf), "%lld\n", (long long)now);
    write_small_file_atomic(lock_path, now_buf);

    int port = 0, ipv6_mode = 0;
    char secret[512];
    if (parse_clash_controller(cfg, &port, &ipv6_mode, secret, sizeof(secret)) == 0) {
        http_delete_connections(port, ipv6_mode, secret);
    }
}

/* ---------- native rules_add ---------- */

static int run_rules_add(const sync_config_t *cfg, addr_snapshot_t *snap, int force) {
    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/rules_add.lock", cfg->state_dir);

    time_t now = time(NULL);
    if (!force) {
        char last_buf[32];
        if (read_small_file(lock_path, last_buf, sizeof(last_buf)) > 0) {
            long long last = strtoll(last_buf, NULL, 10);
            if (last <= (long long)now && (long long)now - last < 2) return 0;
        }
    }

    if (collect_netlink_addrs(snap) != 0) {
        return -1;
    }

    char sig[33];
    compute_addr_signature(snap, sig);

    char now_buf[32];
    snprintf(now_buf, sizeof(now_buf), "%lld\n", (long long)now);

    char sig_path[PATH_MAX];
    snprintf(sig_path, sizeof(sig_path), "%s/net.addr.sig", cfg->state_dir);
    char old_sig[64];
    if (read_small_file(sig_path, old_sig, sizeof(old_sig)) > 0 && strcmp(sig, old_sig) == 0) {
        write_small_file_atomic(lock_path, now_buf);
        clear_links(cfg);
        return 0;
    }

    if (sync_local_ips(cfg, snap) == 0) {
        char sig_line[40];
        snprintf(sig_line, sizeof(sig_line), "%s\n", sig);
        write_small_file_atomic(sig_path, sig_line);
        write_small_file_atomic(lock_path, now_buf);
    }
    clear_links(cfg);
    return 0;
}

/* ---------- native ipv6_refresh (mirrors box.iptables disable_ipv6 / enable_ipv6) ---------- */

static int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static int ipv6_iface_matches_target(const sync_config_t *cfg, const char *name) {
    static const char *const base_prefixes[] = { "rmnet", "ccmni", "seth", "wwan", "pdp" };
    for (size_t i = 0; i < sizeof(base_prefixes) / sizeof(base_prefixes[0]); i++) {
        if (strncmp(name, base_prefixes[i], strlen(base_prefixes[i])) == 0) return 1;
    }
    for (size_t i = 0; i < cfg->ap_count; i++) {
        char clean[MAX_ITEM_LEN];
        size_t n = 0;
        for (const char *p = cfg->ap_list[i]; *p && n < sizeof(clean) - 1; p++) {
            if (*p != '+') clean[n++] = *p;
        }
        clean[n] = '\0';
        if (n > 0 && strncmp(name, clean, n) == 0) return 1;
    }
    return 0;
}

static int ipv6_iface_is_excluded(const sync_config_t *cfg,
                                  char ims_ifaces[MAX_IFACES][IFNAMSIZ], size_t ims_count,
                                  const char *name) {
    if (str_contains_ci(name, "ims")) return 1;
    if (iface_in_list(ims_ifaces, ims_count, name)) return 1;
    for (size_t i = 0; i < cfg->ipv6_exclude_count; i++) {
        if (cfg->ipv6_exclude[i][0] && fnmatch(cfg->ipv6_exclude[i], name, 0) == 0) {
            return 1;
        }
    }
    return 0;
}

typedef struct {
    char (*ims_ifaces)[IFNAMSIZ];
    size_t *ims_count;
    int in_agent;
    int has_ims;
    char cur_iface[IFNAMSIZ];
} ims_parse_ctx_t;

static int caps_has_token(const char *caps_start, const char *end, const char *token) {
    size_t tlen = strlen(token);
    const char *p = caps_start;
    while (p < end && *p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ']' && *p != '}') {
        const char *tok_start = p;
        while (p < end && *p && *p != '&' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' && *p != ']' && *p != '}') {
            p++;
        }
        if ((size_t)(p - tok_start) == tlen && memcmp(tok_start, token, tlen) == 0) {
            return 1;
        }
        if (p < end && *p == '&') p++;
    }
    return 0;
}

static void ims_commit_agent(ims_parse_ctx_t *ctx) {
    if (ctx->in_agent && ctx->has_ims && ctx->cur_iface[0]) {
        add_unique_iface(ctx->ims_ifaces, ctx->ims_count, ctx->cur_iface);
    }
    ctx->in_agent = 0;
    ctx->has_ims = 0;
    ctx->cur_iface[0] = '\0';
}

static void ims_parse_line_cb(const char *line, void *opaque) {
    ims_parse_ctx_t *ctx = (ims_parse_ctx_t *)opaque;

    if (strstr(line, "NetworkAgentInfo{")) {
        ims_commit_agent(ctx);
        ctx->in_agent = 1;
    } else if (ctx->in_agent &&
               (strstr(line, "Requests:") || strstr(line, "NetworkRequest"))) {
        ims_commit_agent(ctx);
        return;
    }

    if (!ctx->in_agent) return;

    const char *ifp = strstr(line, "InterfaceName: ");
    if (ifp) {
        ifp += 15;
        size_t n = 0;
        while (ifp[n] && ifp[n] != ' ' && ifp[n] != '\t' && ifp[n] != '}' &&
               ifp[n] != ',' && ifp[n] != '\r' && ifp[n] != '\n' &&
               n < sizeof(ctx->cur_iface) - 1) {
            ctx->cur_iface[n] = ifp[n];
            n++;
        }
        ctx->cur_iface[n] = '\0';
    }

    const char *nc = strstr(line, "nc{[");
    if (nc) {
        const char *nc_end = strstr(nc, "]}");
        if (!nc_end) nc_end = nc + strlen(nc);
        const char *caps = strstr(nc, "Capabilities: ");
        if (caps && caps < nc_end) {
            if (caps_has_token(caps + 14, nc_end, "IMS")) {
                ctx->has_ims = 1;
            }
        }
    }
}

static void load_ims_ifaces(const addr_snapshot_t *snap,
                            char ims_ifaces[MAX_IFACES][IFNAMSIZ], size_t *ims_count) {
    *ims_count = 0;

    ims_parse_ctx_t pctx;
    memset(&pctx, 0, sizeof(pctx));
    pctx.ims_ifaces = ims_ifaces;
    pctx.ims_count = ims_count;

    char *argv[] = { SYS_DUMPSYS, "connectivity", NULL };
    run_exec_stream_lines(argv, ims_parse_line_cb, &pctx);
    ims_commit_agent(&pctx);

    DIR *dir = opendir("/proc/sys/net/ipv6/conf");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            if (ent->d_name[0] == '.') continue;
            if (str_contains_ci(ent->d_name, "ims")) {
                add_unique_iface(ims_ifaces, ims_count, ent->d_name);
            }
        }
        closedir(dir);
    }

    if (*ims_count == 0) {
        static const char *const cell_prefixes[] = { "rmnet", "ccmni", "seth", "wwan", "pdp" };
        for (size_t i = 0; i < snap->global_v6_iface_count; i++) {
            const char *name = snap->global_v6_ifaces[i];
            int is_cell = 0;
            for (size_t k = 0; k < sizeof(cell_prefixes) / sizeof(cell_prefixes[0]); k++) {
                if (strncmp(name, cell_prefixes[k], strlen(cell_prefixes[k])) == 0) {
                    is_cell = 1;
                    break;
                }
            }
            if (is_cell && !iface_in_list((char (*)[IFNAMSIZ])snap->global_v4_ifaces,
                                          snap->global_v4_iface_count, name)) {
                add_unique_iface(ims_ifaces, ims_count, name);
            }
        }
    }
}

static int ipv6_restore_iface(const char *name) {
    if (!name || !name[0] || strchr(name, '/') || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return 0;
    }
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s", name);
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) return 0;

    char before_dis[16] = {0};
    char before_ra[16] = {0};
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/disable_ipv6", name);
    read_small_file(path, before_dis, sizeof(before_dis));
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/accept_ra", name);
    read_small_file(path, before_ra, sizeof(before_ra));

    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/disable_ipv6", name);
    write_small_file(path, "0\n");
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/accept_ra", name);
    write_small_file(path, "2\n");
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/router_solicitations", name);
    write_small_file(path, "2\n");
    snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/autoconf", name);
    write_small_file(path, "0\n");
    write_small_file(path, "1\n");

    return (strcmp(before_dis, "1") == 0 || strcmp(before_ra, "0") == 0);
}

static void flush_ipv6_route_cache(void) {
    char *argv[] = { SYS_IP, "-6", "route", "flush", "cache", NULL };
    run_exec_status(argv);
}

static int cmp_ifname(const void *a, const void *b) {
    return strcmp((const char *)a, (const char *)b);
}

static void ipv6_refresh_native(const sync_config_t *cfg, const addr_snapshot_t *snap) {
    char tracked_path[PATH_MAX];
    snprintf(tracked_path, sizeof(tracked_path), "%s/ipv6_disabled_ifaces", cfg->state_dir);

    struct stat st;
    int tracked_nonempty = (stat(tracked_path, &st) == 0 && st.st_size > 0);

    if (strcmp(cfg->ipv6, "disable") != 0 && !tracked_nonempty) {
        return;
    }

    if (iptables_lock_acquire(cfg, 5) != 0) {
        net_sync_log(cfg, "Warn", "Firewall rule lock wait timed out, skipping ipv6-refresh, PID %d.",
                     (int)getpid());
        net_sync_audit(cfg, "skip-busy ipv6-refresh pid=%d", (int)getpid());
        return;
    }

    if (strcmp(cfg->ipv6, "disable") != 0) {
        FILE *f = fopen(tracked_path, "r");
        strbuf_t restored;
        sb_init(&restored);
        if (f) {
            char line[128];
            while (fgets(line, sizeof(line), f)) {
                trim_crlf(line);
                if (!line[0]) continue;
                if (ipv6_restore_iface(line)) {
                    sb_appendf(&restored, "%s%s", restored.len ? " " : "", line);
                }
            }
            fclose(f);
            unlink(tracked_path);
        }
        if (restored.len > 0) {
            flush_ipv6_route_cache();
            net_sync_log(cfg, "Info", "IPv6 interfaces restored: %s.", restored.data);
        }
        sb_free(&restored);
        iptables_lock_release(cfg);
        return;
    }

    char ims_ifaces[MAX_IFACES][IFNAMSIZ];
    size_t ims_count = 0;
    load_ims_ifaces(snap, ims_ifaces, &ims_count);

    char keep_ifaces[MAX_IFACES][IFNAMSIZ];
    size_t keep_count = 0;
    strbuf_t restored, changed;
    sb_init(&restored);
    sb_init(&changed);

    FILE *tf = fopen(tracked_path, "r");
    if (tf) {
        char line[128];
        while (fgets(line, sizeof(line), tf)) {
            trim_crlf(line);
            if (!line[0]) continue;
            if (ipv6_iface_is_excluded(cfg, ims_ifaces, ims_count, line) ||
                !ipv6_iface_matches_target(cfg, line)) {
                if (ipv6_restore_iface(line)) {
                    sb_appendf(&restored, "%s%s", restored.len ? " " : "", line);
                }
            } else {
                add_unique_iface(keep_ifaces, &keep_count, line);
            }
        }
        fclose(tf);
    }

    DIR *dir = opendir("/proc/sys/net/ipv6/conf");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir))) {
            const char *name = ent->d_name;
            if (name[0] == '.') continue;
            if (strcmp(name, "all") == 0 || strcmp(name, "default") == 0 ||
                strcmp(name, "lo") == 0 || strcmp(name, "self") == 0) {
                continue;
            }
            if (!ipv6_iface_matches_target(cfg, name)) continue;
            if (ipv6_iface_is_excluded(cfg, ims_ifaces, ims_count, name)) continue;

            int already = iface_in_list(keep_ifaces, keep_count, name);
            if (!already && !iface_in_list((char (*)[IFNAMSIZ])snap->global_v6_ifaces,
                                           snap->global_v6_iface_count, name)) {
                continue;
            }

            char p_dis[PATH_MAX], p_ra[PATH_MAX];
            snprintf(p_dis, sizeof(p_dis), "/proc/sys/net/ipv6/conf/%s/disable_ipv6", name);
            snprintf(p_ra, sizeof(p_ra), "/proc/sys/net/ipv6/conf/%s/accept_ra", name);
            write_small_file(p_dis, "1\n");
            write_small_file(p_ra, "0\n");

            if (!already) {
                char check_val[16] = {0};
                if (read_small_file(p_dis, check_val, sizeof(check_val)) > 0 &&
                    strcmp(check_val, "1") == 0) {
                    add_unique_iface(keep_ifaces, &keep_count, name);
                    sb_appendf(&changed, "%s%s", changed.len ? " " : "", name);
                }
            }
        }
        closedir(dir);
    }

    if (keep_count > 0) {
        if (keep_count > 1) {
            qsort(keep_ifaces, keep_count, sizeof(keep_ifaces[0]), cmp_ifname);
        }
        strbuf_t list_buf;
        sb_init(&list_buf);
        for (size_t i = 0; i < keep_count; i++) {
            sb_appendf(&list_buf, "%s\n", keep_ifaces[i]);
        }
        if (list_buf.data) {
            write_small_file_atomic(tracked_path, list_buf.data);
        }
        sb_free(&list_buf);
    } else {
        unlink(tracked_path);
    }

    if (restored.len > 0) {
        flush_ipv6_route_cache();
        net_sync_log(cfg, "Info", "IPv6 interfaces restored: %s.", restored.data);
    }
    if (changed.len > 0) {
        net_sync_log(cfg, "Warn", "IPv6 interfaces disabled: %s.", changed.data);
    }

    sb_free(&restored);
    sb_free(&changed);
    iptables_lock_release(cfg);
}

/* ---------- native check-fast (mirrors box.iptables check-fast) ---------- */

static int check_ipt_hook(const char *bin, const char *table, const char *chain, const char *target) {
    char *argv[] = {
        (char *)bin, "-w", "5", "-t", (char *)table, "-C", (char *)chain, "-j", (char *)target, NULL
    };
    return run_exec_status(argv) == 0;
}

typedef struct {
    const char *needle;
    int found;
} stream_substr_ctx_t;

static void stream_substr_cb(const char *line, void *opaque) {
    stream_substr_ctx_t *ctx = (stream_substr_ctx_t *)opaque;
    if (!ctx->found && strstr(line, ctx->needle)) {
        ctx->found = 1;
    }
}

static int check_mark_rule_native(int ipv6) {
    stream_substr_ctx_t ctx = { .needle = MARK_MATCH, .found = 0 };
    char *argv4[] = { SYS_IP, "rule", "show", NULL };
    char *argv6[] = { SYS_IP, "-6", "rule", "show", NULL };
    if (run_exec_stream_lines(ipv6 ? argv6 : argv4, stream_substr_cb, &ctx) != 0) return 0;
    return ctx.found;
}

static int check_mark_route_native(int ipv6) {
    stream_substr_ctx_t ctx = { .needle = ROUTE_MATCH, .found = 0 };
    char *argv4[] = { SYS_IP, "route", "show", "table", TABLE_ID, NULL };
    char *argv6[] = { SYS_IP, "-6", "route", "show", "table", TABLE_ID, NULL };
    if (run_exec_stream_lines(ipv6 ? argv6 : argv4, stream_substr_cb, &ctx) != 0) return 0;
    return ctx.found;
}

static int check_gate_lists_ready(const sync_config_t *cfg) {
    char p4[PATH_MAX], p6[PATH_MAX];
    struct stat st;
    snprintf(p4, sizeof(p4), "%s/iptables.gates.4", cfg->state_dir);
    if (stat(p4, &st) != 0 || st.st_size <= 0) return 0;
    if (strcmp(cfg->ipv6, "enable") == 0) {
        snprintf(p6, sizeof(p6), "%s/iptables.gates.6", cfg->state_dir);
        if (stat(p6, &st) != 0 || st.st_size <= 0) return 0;
    }
    return 1;
}

static int check_gate_file(const char *gate_list_path, const char *ipt_bin,
                           const char *marker, int *count_inout) {
    FILE *f = fopen(gate_list_path, "r");
    if (!f) return 1;

    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char table[32], chain[64];
        if (sscanf(line, "%31s %63s", table, chain) != 2) continue;

        char out[4096];
        size_t len = 0;
        char *argv[] = { (char *)ipt_bin, "-w", "10", "-t", table, "-S", chain, NULL };
        if (run_exec(argv, NULL, 0, out, sizeof(out), &len) != 0) {
            fclose(f);
            return 0;
        }
        /* Match `sed -n '2p' | grep -q "$marker"` */
        char *nl1 = strchr(out, '\n');
        if (!nl1) {
            fclose(f);
            return 0;
        }
        char *line2 = nl1 + 1;
        char *nl2 = strchr(line2, '\n');
        if (nl2) *nl2 = '\0';
        if (!strstr(line2, marker)) {
            fclose(f);
            return 0;
        }
        (*count_inout)++;
    }
    fclose(f);
    return 1;
}

static int check_gate_state(const sync_config_t *cfg, const char *expected) {
    if (!check_gate_lists_ready(cfg)) return 0;
    const char *marker = (strcmp(expected, "arm") == 0) ? "SURF_GATE_ON" : "SURF_GATE_OFF";

    char p4[PATH_MAX], p6[PATH_MAX];
    snprintf(p4, sizeof(p4), "%s/iptables.gates.4", cfg->state_dir);
    snprintf(p6, sizeof(p6), "%s/iptables.gates.6", cfg->state_dir);

    int count = 0;
    struct stat st;
    if (stat(p4, &st) == 0 && st.st_size > 0) {
        if (!check_gate_file(p4, SYS_IPTABLES, marker, &count)) return 0;
    }
    if (stat(p6, &st) == 0 && st.st_size > 0) {
        if (!check_gate_file(p6, SYS_IP6TABLES, marker, &count)) return 0;
    }
    return count > 0;
}

typedef struct {
    const char *const *prefs;
    size_t count;
    unsigned int mask;
} pref_match_ctx_t;

static void stream_pref_cb(const char *line, void *opaque) {
    pref_match_ctx_t *ctx = (pref_match_ctx_t *)opaque;
    for (size_t i = 0; i < ctx->count; i++) {
        if ((ctx->mask & (1u << i)) == 0 &&
            strncmp(line, ctx->prefs[i], strlen(ctx->prefs[i])) == 0) {
            ctx->mask |= (1u << i);
        }
    }
}

static int check_rules_native(const sync_config_t *cfg, const char *method) {
    strbuf_t missing;
    sb_init(&missing);

    int check_v6 = (strcmp(cfg->ipv6, "enable") == 0);
    int is_whitelist = (strcmp(cfg->proxy_mode, "whitelist") == 0);

    if (strcmp(cfg->proxy_mode, "core") == 0) {
        if (if_nametoindex(cfg->tun_device) == 0) {
            sb_appendf(&missing, " tun:%s", cfg->tun_device);
        }
        char *ip_argv[] = { SYS_IP, "rule", "show", NULL };

        if (cfg->enable_ap_proxy) {
            static const char *const prefs[] = {
                "5000:", "5010:", "5020:", "5030:", "5040:", "5050:", "6000:", "7000:", "8000:"
            };
            pref_match_ctx_t pctx = {
                .prefs = prefs,
                .count = sizeof(prefs) / sizeof(prefs[0]),
                .mask = 0
            };
            run_exec_stream_lines(ip_argv, stream_pref_cb, &pctx);
            for (size_t i = 0; i < pctx.count; i++) {
                if ((pctx.mask & (1u << i)) == 0) {
                    sb_appendf(&missing, " tun-ip-%.*s", (int)(strlen(prefs[i]) - 1), prefs[i]);
                }
            }
            char *r1[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-o", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
            char *r2[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-i", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
            char *r3[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-o", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
            char *r4[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-i", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
            if (run_exec_status(r1) != 0) sb_appendf(&missing, " tun-forward-out");
            if (run_exec_status(r2) != 0) sb_appendf(&missing, " tun-forward-in");
            if (run_exec_status(r3) != 0) sb_appendf(&missing, " ip6-tun-forward-out");
            if (run_exec_status(r4) != 0) sb_appendf(&missing, " ip6-tun-forward-in");
        } else {
            static const char *const pref8990[] = { "8990:" };
            pref_match_ctx_t pctx = { .prefs = pref8990, .count = 1, .mask = 0 };
            run_exec_stream_lines(ip_argv, stream_pref_cb, &pctx);
            if ((pctx.mask & 1u) == 0) {
                sb_appendf(&missing, " tun-ip-8990");
            }
        }
    } else {
        if (strcmp(method, "TPROXY") == 0) {
            if (!check_ipt_hook(SYS_IPTABLES, "mangle", "PREROUTING", "BOX_EXTERNAL"))
                sb_appendf(&missing, " mangle/PREROUTING/BOX_EXTERNAL");
            if (!check_ipt_hook(SYS_IPTABLES, "mangle", "OUTPUT", "BOX_LOCAL"))
                sb_appendf(&missing, " mangle/OUTPUT/BOX_LOCAL");
            if (!check_mark_rule_native(0))
                sb_appendf(&missing, " ip-rule-%s", TABLE_ID);
            if (!check_mark_route_native(0))
                sb_appendf(&missing, " ip-route-%s", TABLE_ID);

            char *tp4_tcp[] = {
                SYS_IPTABLES, "-w", "5", "-t", "mangle", "-C", "BOX_EXTERNAL",
                "-p", "tcp", "-i", "lo", "-j", "TPROXY",
                "--on-port", (char *)cfg->tproxy_port, "--tproxy-mark", MARK_ID, NULL
            };
            char *tp4_udp[] = {
                SYS_IPTABLES, "-w", "5", "-t", "mangle", "-C", "BOX_EXTERNAL",
                "-p", "udp", "-i", "lo", "-j", "TPROXY",
                "--on-port", (char *)cfg->tproxy_port, "--tproxy-mark", MARK_ID, NULL
            };
            if (run_exec_status(tp4_tcp) != 0) sb_appendf(&missing, " tproxy-v4-tcp");
            if (run_exec_status(tp4_udp) != 0) sb_appendf(&missing, " tproxy-v4-udp");

            if (!is_whitelist) {
                char *mk4_tcp[] = {
                    SYS_IPTABLES, "-w", "5", "-t", "mangle", "-C", "BOX_LOCAL",
                    "-p", "tcp", "-j", "MARK", "--set-xmark", MARK_ID, NULL
                };
                char *mk4_udp[] = {
                    SYS_IPTABLES, "-w", "5", "-t", "mangle", "-C", "BOX_LOCAL",
                    "-p", "udp", "-j", "MARK", "--set-xmark", MARK_ID, NULL
                };
                if (run_exec_status(mk4_tcp) != 0) sb_appendf(&missing, " mark-v4-tcp");
                if (run_exec_status(mk4_udp) != 0) sb_appendf(&missing, " mark-v4-udp");
            }

            if (check_v6) {
                if (!check_ipt_hook(SYS_IP6TABLES, "mangle", "PREROUTING", "BOX_EXTERNAL"))
                    sb_appendf(&missing, " ip6/mangle/PREROUTING/BOX_EXTERNAL");
                if (!check_ipt_hook(SYS_IP6TABLES, "mangle", "OUTPUT", "BOX_LOCAL"))
                    sb_appendf(&missing, " ip6/mangle/OUTPUT/BOX_LOCAL");
                if (!check_mark_rule_native(1))
                    sb_appendf(&missing, " ip6-rule-%s", TABLE_ID);
                if (!check_mark_route_native(1))
                    sb_appendf(&missing, " ip6-route-%s", TABLE_ID);

                char *fk6_ext[] = {
                    SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "BOX_EXTERNAL",
                    "-d", (char *)cfg->fake_ip_range6, "-m", "comment", "--comment", "SURF_FAKE6", NULL
                };
                char *fk6_loc[] = {
                    SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "BOX_LOCAL",
                    "-d", (char *)cfg->fake_ip_range6, "-m", "comment", "--comment", "SURF_FAKE6", NULL
                };
                if (run_exec_status(fk6_ext) != 0) sb_appendf(&missing, " ip6-fake6-external");
                if (run_exec_status(fk6_loc) != 0) sb_appendf(&missing, " ip6-fake6-local");

                char *tp6_tcp[] = {
                    SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "BOX_EXTERNAL",
                    "-p", "tcp", "-i", "lo", "-j", "TPROXY",
                    "--on-port", (char *)cfg->tproxy_port, "--tproxy-mark", MARK_ID, NULL
                };
                char *tp6_udp[] = {
                    SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "BOX_EXTERNAL",
                    "-p", "udp", "-i", "lo", "-j", "TPROXY",
                    "--on-port", (char *)cfg->tproxy_port, "--tproxy-mark", MARK_ID, NULL
                };
                if (run_exec_status(tp6_tcp) != 0) sb_appendf(&missing, " tproxy-v6-tcp");
                if (run_exec_status(tp6_udp) != 0) sb_appendf(&missing, " tproxy-v6-udp");

                if (!is_whitelist) {
                    char *mk6_tcp[] = {
                        SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "BOX_LOCAL",
                        "-p", "tcp", "-j", "MARK", "--set-xmark", MARK_ID, NULL
                    };
                    char *mk6_udp[] = {
                        SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "BOX_LOCAL",
                        "-p", "udp", "-j", "MARK", "--set-xmark", MARK_ID, NULL
                    };
                    if (run_exec_status(mk6_tcp) != 0) sb_appendf(&missing, " mark-v6-tcp");
                    if (run_exec_status(mk6_udp) != 0) sb_appendf(&missing, " mark-v6-udp");
                }
            }
        } else if (strcmp(method, "REDIRECT") == 0 ||
                   strcmp(method, "REDIRECT_FALLBACK") == 0 ||
                   strcmp(method, "MIXED") == 0) {
            if (!check_ipt_hook(SYS_IPTABLES, "nat", "PREROUTING", "BOX_EXTERNAL"))
                sb_appendf(&missing, " nat/PREROUTING/BOX_EXTERNAL");
            if (!check_ipt_hook(SYS_IPTABLES, "nat", "OUTPUT", "BOX_LOCAL"))
                sb_appendf(&missing, " nat/OUTPUT/BOX_LOCAL");

            char *rd_ext[] = {
                SYS_IPTABLES, "-w", "5", "-t", "nat", "-C", "BOX_EXTERNAL",
                "-p", "tcp", "-i", "lo", "-j", "REDIRECT", "--to-ports", (char *)cfg->redir_port, NULL
            };
            if (run_exec_status(rd_ext) != 0) sb_appendf(&missing, " redirect-v4-tcp");

            if (!is_whitelist) {
                char *rd_loc[] = {
                    SYS_IPTABLES, "-w", "5", "-t", "nat", "-C", "BOX_LOCAL",
                    "-p", "tcp", "-j", "REDIRECT", "--to-ports", (char *)cfg->redir_port, NULL
                };
                if (run_exec_status(rd_loc) != 0) sb_appendf(&missing, " redirect-v4-local");
            }

            if (strcmp(method, "MIXED") == 0 && cfg->enable_ap_proxy) {
                if (if_nametoindex(cfg->tun_device) == 0)
                    sb_appendf(&missing, " tun:%s", cfg->tun_device);
                char *r1[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-o", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
                char *r2[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-i", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
                char *r3[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-o", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
                char *r4[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "FORWARD", "-i", (char *)cfg->tun_device, "-j", "ACCEPT", NULL };
                if (run_exec_status(r1) != 0) sb_appendf(&missing, " tun-forward-out");
                if (run_exec_status(r2) != 0) sb_appendf(&missing, " tun-forward-in");
                if (run_exec_status(r3) != 0) sb_appendf(&missing, " ip6-tun-forward-out");
                if (run_exec_status(r4) != 0) sb_appendf(&missing, " ip6-tun-forward-in");
            }
        } else {
            sb_appendf(&missing, " unknown-method:%s", method);
        }

        char *in4_lo[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "BOX_INPUT_FILTER", "-i", "lo", "-j", "RETURN", NULL };
        char *in4_ic[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "BOX_INPUT_FILTER", "-p", "icmp", "-j", "RETURN", NULL };
        char *in4_dp[] = { SYS_IPTABLES, "-w", "5", "-t", "filter", "-C", "BOX_INPUT_FILTER", "-d", "127.0.0.1", "-j", "DROP", NULL };
        if (run_exec_status(in4_lo) != 0) sb_appendf(&missing, " box-input-lo");
        if (run_exec_status(in4_ic) != 0) sb_appendf(&missing, " box-input-icmp");
        if (run_exec_status(in4_dp) != 0) sb_appendf(&missing, " box-input-v4-drop");

        if (check_v6 && strcmp(method, "TPROXY") == 0) {
            char *in6_lo[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "BOX_INPUT_FILTER", "-i", "lo", "-j", "RETURN", NULL };
            char *in6_ic[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "BOX_INPUT_FILTER", "-p", "ipv6-icmp", "-j", "RETURN", NULL };
            char *in6_dp[] = { SYS_IP6TABLES, "-w", "5", "-t", "filter", "-C", "BOX_INPUT_FILTER", "-d", "::1", "-j", "DROP", NULL };
            if (run_exec_status(in6_lo) != 0) sb_appendf(&missing, " ip6-box-input-lo");
            if (run_exec_status(in6_ic) != 0) sb_appendf(&missing, " ip6-box-input-icmp");
            if (run_exec_status(in6_dp) != 0) sb_appendf(&missing, " box-input-v6-drop");
        }

        int need_dns = (strcmp(cfg->bin_name, "clash") == 0) ||
                       (strcmp(cfg->bin_name, "mihomo") == 0 && cfg->mihomo_dns_forward);
        if (need_dns) {
            if (!check_ipt_hook(SYS_IPTABLES, "nat", "OUTPUT", "CLASH_DNS_LOCAL"))
                sb_appendf(&missing, " nat/OUTPUT/CLASH_DNS_LOCAL");
            if (!check_ipt_hook(SYS_IPTABLES, "nat", "PREROUTING", "CLASH_DNS_EXTERNAL"))
                sb_appendf(&missing, " nat/PREROUTING/CLASH_DNS_EXTERNAL");

            char *dns4_ext[] = {
                SYS_IPTABLES, "-w", "5", "-t", "nat", "-C", "CLASH_DNS_EXTERNAL",
                "-p", "udp", "--dport", "53", "-j", "REDIRECT", "--to-ports", (char *)cfg->clash_dns_port, NULL
            };
            char *dns4_loc[] = {
                SYS_IPTABLES, "-w", "5", "-t", "nat", "-C", "CLASH_DNS_LOCAL",
                "-p", "udp", "--dport", "53", "-j", "REDIRECT", "--to-ports", (char *)cfg->clash_dns_port, NULL
            };
            if (run_exec_status(dns4_ext) != 0) sb_appendf(&missing, " dns-v4-external");
            if (run_exec_status(dns4_loc) != 0) sb_appendf(&missing, " dns-v4-local");

            if (strcmp(method, "TPROXY") == 0 && check_v6) {
                if (!check_ipt_hook(SYS_IP6TABLES, "mangle", "OUTPUT", "CLASH_DNS_LOCAL"))
                    sb_appendf(&missing, " ip6/mangle/OUTPUT/CLASH_DNS_LOCAL");
                if (!check_ipt_hook(SYS_IP6TABLES, "mangle", "PREROUTING", "CLASH_DNS_EXTERNAL"))
                    sb_appendf(&missing, " ip6/mangle/PREROUTING/CLASH_DNS_EXTERNAL");

                char *dns6_ext[] = {
                    SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "CLASH_DNS_EXTERNAL",
                    "-p", "udp", "--dport", "53", "-j", "TPROXY",
                    "--on-port", (char *)cfg->tproxy_port, "--tproxy-mark", MARK_ID, NULL
                };
                char *dns6_loc[] = {
                    SYS_IP6TABLES, "-w", "5", "-t", "mangle", "-C", "CLASH_DNS_LOCAL",
                    "-p", "udp", "--dport", "53", "-j", "MARK", "--set-xmark", MARK_ID, NULL
                };
                if (run_exec_status(dns6_ext) != 0) sb_appendf(&missing, " dns-v6-external");
                if (run_exec_status(dns6_loc) != 0) sb_appendf(&missing, " dns-v6-local");
            }
        }
    }

    if (missing.len > 0) {
        net_sync_log(cfg, "Error", "Rule chain health check failed, method %s:%s.", method, missing.data);
        sb_free(&missing);
        return 0;
    }
    sb_free(&missing);
    return 1;
}

static int check_fast_native(const sync_config_t *cfg) {
    char phase_path[PATH_MAX], phase[32] = {0};
    snprintf(phase_path, sizeof(phase_path), "%s/iptables.phase", cfg->state_dir);
    read_small_file(phase_path, phase, sizeof(phase));
    if (strcmp(phase, "ready") != 0) {
        net_sync_log(cfg, "Error", "Rule chain health check failed, phase %s.",
                     phase[0] ? phase : "unknown");
        return 0;
    }

    if (check_gate_lists_ready(cfg)) {
        char gate_path[PATH_MAX], expected[32] = {0};
        snprintf(gate_path, sizeof(gate_path), "%s/iptables.gate", cfg->state_dir);
        if (read_small_file(gate_path, expected, sizeof(expected)) <= 0 || !expected[0]) {
            net_sync_log(cfg, "Error", "Rule chain health check failed, gate state file missing.");
            return 0;
        }
        if (!check_gate_state(cfg, expected)) {
            net_sync_log(cfg, "Error",
                         "Rule chain health check failed, unexpected gate state, expected %s.",
                         expected);
            return 0;
        }
    }

    char method_path[PATH_MAX], method[32] = {0};
    snprintf(method_path, sizeof(method_path), "%s/iptables.method", cfg->state_dir);
    if (read_small_file(method_path, method, sizeof(method)) <= 0 || !method[0]) {
        snprintf(method, sizeof(method), "%s", cfg->proxy_method);
    }
    return check_rules_native(cfg, method);
}

static int iptables_build_active(const sync_config_t *cfg) {
    char pid_file[PATH_MAX];
    snprintf(pid_file, sizeof(pid_file), "%s/iptables.lock.d/pid", cfg->state_dir);
    char owner_buf[32];
    if (read_small_file(pid_file, owner_buf, sizeof(owner_buf)) <= 0) return 0;
    pid_t owner = (pid_t)atoi(owner_buf);
    return proc_is_alive_and_matches(owner, "box.iptables", "box_monitor");
}

static int repair_lock_active(const sync_config_t *cfg) {
    char pid_file[PATH_MAX];
    snprintf(pid_file, sizeof(pid_file), "%s/repair.lock.d/pid", cfg->state_dir);
    char owner_buf[32];
    if (read_small_file(pid_file, owner_buf, sizeof(owner_buf)) <= 0) return 0;
    pid_t owner = (pid_t)atoi(owner_buf);
    return proc_is_alive_and_matches(owner, "box.iptables", NULL);
}

static int can_repair_native(const sync_config_t *cfg, const char *phase) {
    if (strcmp(phase, "stopped") == 0) return 0;
    if (iptables_build_active(cfg)) return 0;
    if (repair_lock_active(cfg)) return 0;

    int stale_phase = (strcmp(phase, "building") == 0 || strcmp(phase, "stopping") == 0);
    if (!stale_phase) {
        char path[PATH_MAX], buf[32];
        time_t now = time(NULL);

        snprintf(path, sizeof(path), "%s/iptables.repair_ts", cfg->state_dir);
        if (read_small_file(path, buf, sizeof(buf)) > 0) {
            long long last = strtoll(buf, NULL, 10);
            if (last > 0 && last <= (long long)now && (long long)now - last < 60) {
                net_sync_audit(cfg, "repair-cooldown pid=%d", (int)getpid());
                return 0;
            }
        }

        snprintf(path, sizeof(path), "%s/iptables.repair_cnt", cfg->state_dir);
        if (read_small_file(path, buf, sizeof(buf)) > 0) {
            long cnt = strtol(buf, NULL, 10);
            if (cnt >= REPAIR_LIMIT) {
                net_sync_audit(cfg, "repair-limit pid=%d count=%ld", (int)getpid(), cnt);
                return 0;
            }
        }
    }
    return 1;
}

static void spawn_repair_bg(const sync_config_t *cfg) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        setsid();
        pid_t gc = fork();
        if (gc != 0) _exit(0);

        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);

        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        move_fd_above_stdio(&devnull);

        char log_path[PATH_MAX];
        snprintf(log_path, sizeof(log_path), "%s/run.log", cfg->run_path);
        int out_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        move_fd_above_stdio(&out_fd);

        snprintf(log_path, sizeof(log_path), "%s/run_error.log", cfg->run_path);
        int err_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        move_fd_above_stdio(&err_fd);

        if (devnull >= 0) dup2(devnull, STDIN_FILENO);
        if (out_fd >= 0) dup2(out_fd, STDOUT_FILENO);
        else if (devnull >= 0) dup2(devnull, STDOUT_FILENO);
        if (err_fd >= 0) dup2(err_fd, STDERR_FILENO);
        else if (devnull >= 0) dup2(devnull, STDERR_FILENO);

        if (devnull > STDERR_FILENO) close(devnull);
        if (out_fd > STDERR_FILENO) close(out_fd);
        if (err_fd > STDERR_FILENO) close(err_fd);

        char script[PATH_MAX];
        snprintf(script, sizeof(script), "%s/box.iptables", cfg->scripts_dir);
        execl(script, script, "repair", (char *)NULL);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
}

/* ---------- cold boot boot_stable.flag delayed native sync ---------- */

static void schedule_boot_stable_sync(const sync_config_t *cfg) {
    char flag_path[PATH_MAX];
    snprintf(flag_path, sizeof(flag_path), "%s/boot_stable.flag", cfg->state_dir);
    if (access(flag_path, F_OK) == 0) return;

    long up = read_uptime_sec();
    if (up >= 360) return;

    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        setsid();
        pid_t gc = fork();
        if (gc != 0) _exit(0);

        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_IGN);

        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        move_fd_above_stdio(&devnull);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        char flock_path[PATH_MAX];
        snprintf(flock_path, sizeof(flock_path), "%s/boot_stable.flock", cfg->state_dir);
        int lfd = open(flock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        if (lfd < 0) _exit(0);
        if (flock(lfd, LOCK_EX | LOCK_NB) != 0) {
            close(lfd);
            _exit(0);
        }

        struct timespec req = { .tv_sec = 60, .tv_nsec = 0 };
        while (nanosleep(&req, &req) < 0 && errno == EINTR) {}

        if (access(flag_path, F_OK) != 0) {
            char sync_flock_path[PATH_MAX];
            snprintf(sync_flock_path, sizeof(sync_flock_path), "%s/net_sync.flock", cfg->state_dir);
            int sfd = open(sync_flock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
            if (sfd >= 0) {
                while (flock(sfd, LOCK_EX) < 0 && errno == EINTR) {}
            }

            sync_config_t fresh_cfg;
            load_sync_config(&fresh_cfg, cfg->scripts_dir);
            addr_snapshot_t snap;
            snap_init(&snap);
            run_rules_add(&fresh_cfg, &snap, 0);
            snap_free(&snap);
            write_small_file_atomic(flag_path, "");

            if (sfd >= 0) close(sfd);
        }

        close(lfd);
        _exit(0);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
}

static int bypass_present_native(void) {
    static const char *const bins[2] = { SYS_IPTABLES, SYS_IP6TABLES };
    static const char *const tables[2] = { "mangle", "nat" };
    static const char *const chains[4] = {
        "BOX_LOCAL", "BOX_EXTERNAL", "CLASH_DNS_LOCAL", "CLASH_DNS_EXTERNAL"
    };

    int found = 0;
    for (size_t b = 0; b < 2; b++) {
        for (size_t c = 0; c < 4; c++) {
            for (size_t t = 0; t < 2; t++) {
                if (!chain_exists(bins[b], tables[t], chains[c])) continue;
                found = 1;
                char *acc_argv[] = {
                    (char *)bins[b], "-w", "5", "-t", (char *)tables[t],
                    "-C", "NET_BYPASS", "-j", "ACCEPT", NULL
                };
                if (run_exec_status(acc_argv) != 0) return 0;
                if (!check_ipt_hook(bins[b], tables[t], chains[c], "NET_BYPASS")) return 0;
            }
        }
    }
    return found;
}

/* ---------- public API ---------- */

int box_net_sync_run(const char *scripts_dir, int force_rules_add) {
    setenv("TZ", "Asia/Shanghai", 1);
    tzset();
    signal(SIGPIPE, SIG_IGN);

    sync_config_t cfg;
    load_sync_config(&cfg, scripts_dir);

    mkdir(cfg.run_path, 0755);
    mkdir(cfg.state_dir, 0700);
    chmod(cfg.state_dir, 0700);

    char sync_lock_path[PATH_MAX];
    snprintf(sync_lock_path, sizeof(sync_lock_path), "%s/net_sync.flock", cfg.state_dir);
    int sync_fd = open(sync_lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (sync_fd >= 0) {
        while (flock(sync_fd, LOCK_EX) < 0 && errno == EINTR) {}
    }

    addr_snapshot_t snap;
    snap_init(&snap);
    run_rules_add(&cfg, &snap, force_rules_add);

    if (proc_exists_by_name(cfg.bin_name)) {
        int snap_ready = (snap.all_count > 0);
        if (!snap_ready && strcmp(cfg.ipv6, "disable") == 0) {
            snap_ready = (collect_netlink_addrs(&snap) == 0);
        }
        if (strcmp(cfg.ipv6, "disable") != 0 || snap_ready) {
            ipv6_refresh_native(&cfg, &snap);
        }

        char disable_path[PATH_MAX], manual_path[PATH_MAX], disabled_path[PATH_MAX];
        snprintf(disable_path, sizeof(disable_path), "%s/disable", NET_SYNC_MODULE_DIR);
        snprintf(manual_path, sizeof(manual_path), "%s/manual", cfg.box_path);
        snprintf(disabled_path, sizeof(disabled_path), "%s/iptables_disabled", cfg.state_dir);

        if (access(disable_path, F_OK) != 0 &&
            access(manual_path, F_OK) != 0 &&
            access(disabled_path, F_OK) != 0) {
            char phase_path[PATH_MAX], phase[32] = {0};
            snprintf(phase_path, sizeof(phase_path), "%s/iptables.phase", cfg.state_dir);
            read_small_file(phase_path, phase, sizeof(phase));

            if (strcmp(phase, "ready") != 0) {
                if (can_repair_native(&cfg, phase)) {
                    spawn_repair_bg(&cfg);
                }
            } else if (!iptables_build_active(&cfg) && !check_fast_native(&cfg)) {
                if (can_repair_native(&cfg, phase)) {
                    spawn_repair_bg(&cfg);
                }
            }
        }
    }

    snap_free(&snap);
    if (sync_fd >= 0) {
        close(sync_fd);
    }

    schedule_boot_stable_sync(&cfg);
    return 0;
}

int box_net_control_needed(const char *scripts_dir) {
    sync_config_t cfg;
    load_sync_config(&cfg, scripts_dir);
    if (cfg.enable_network_service_control) return 1;

    char marker[PATH_MAX];
    snprintf(marker, sizeof(marker), "%s/wifi_bypassed", cfg.state_dir);
    if (access(marker, F_OK) == 0) return 1;

    /* Fast check: only run full bypass_present_native() if any NET_BYPASS chain exists. */
    if (chain_exists(SYS_IPTABLES, "mangle", "NET_BYPASS") ||
        chain_exists(SYS_IPTABLES, "nat", "NET_BYPASS") ||
        chain_exists(SYS_IP6TABLES, "mangle", "NET_BYPASS") ||
        chain_exists(SYS_IP6TABLES, "nat", "NET_BYPASS")) {
        return bypass_present_native();
    }
    return 0;
}

int box_watchers_alive(const char *scripts_dir) {
    (void)scripts_dir;
    return proc_exists_matching_argv("box_monitor", "addr") &&
           proc_exists_matching_argv("box_guard", "guard");
}

static void resolve_default_scripts_dir(char *out, size_t out_size) {
    snprintf(out, out_size, "/data/adb/box_bll/scripts");
    char exe_path[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe_path, sizeof(exe_path) - 1);
    if (n <= 0) return;
    exe_path[n] = '\0';
    char dir_buf[PATH_MAX];
    snprintf(dir_buf, sizeof(dir_buf), "%s", exe_path);
    char *dir = dirname(dir_buf);
    if (!dir || !dir[0]) return;

    char base_buf[PATH_MAX];
    snprintf(base_buf, sizeof(base_buf), "%s", dir);
    char *base = basename(base_buf);
    if (strcmp(base, "bin") == 0) {
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/../scripts", dir);
        char resolved[PATH_MAX];
        if (realpath(candidate, resolved)) {
            snprintf(out, out_size, "%s", resolved);
        } else {
            snprintf(out, out_size, "%s", candidate);
        }
    } else {
        snprintf(out, out_size, "%s", dir);
    }
}

int box_net_sync_main(int argc, char **argv) {
    int force = 0;
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--force") == 0 || strcmp(argv[i], "force") == 0 ||
            strcmp(argv[i], "netlink:addr") == 0) {
            force = 1;
        }
    }
    char scripts_dir[PATH_MAX];
    resolve_default_scripts_dir(scripts_dir, sizeof(scripts_dir));
    return box_net_sync_run(scripts_dir, force);
}
