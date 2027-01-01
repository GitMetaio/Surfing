#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <linux/if_addr.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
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

void box_escape_app_cgroup(void);

#define DEBOUNCE_MS 1000
#define MAX_WAIT_MS 3000

static volatile sig_atomic_t g_stop = 0;

static char g_scripts_dir[PATH_MAX] = "/data/adb/box_bll/scripts";
static char g_box_path[PATH_MAX] = "/data/adb/box_bll";
static char g_state_dir[PATH_MAX] = "/dev/.surfing";

static int g_enable_ctr = 0;
static int g_lo_ifindex = 0;
static int g_pending = 0;
static long long g_pending_since_ms = 0;
static long long g_deadline_ms = 0;
static pid_t g_child = -1;
static int g_child_stage = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static long long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void schedule_pending(void) {
    long long now = now_ms();
    if (!g_pending) g_pending_since_ms = now;
    g_pending = 1;
    long long deadline = now + DEBOUNCE_MS;
    long long max_deadline = g_pending_since_ms + MAX_WAIT_MS;
    g_deadline_ms = deadline < max_deadline ? deadline : max_deadline;
}

static void parse_config_line(const char *line, const char *key, char *out, size_t out_size) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    size_t key_len = strlen(key);
    if (strncmp(p, key, key_len) != 0 || p[key_len] != '=') return;
    p += key_len + 1;
    while (*p == ' ' || *p == '\t') p++;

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
    if (strncmp(value, box_var, box_var_len) == 0) {
        snprintf(out, out_size, "%s%s", g_box_path, value + box_var_len);
    } else {
        snprintf(out, out_size, "%s", value);
    }
}

static void load_config(void) {
    char config_path[PATH_MAX];
    snprintf(config_path, sizeof(config_path), "%s/box.config", g_scripts_dir);

    FILE *f = fopen(config_path, "r");
    if (!f) return;

    char *line = NULL;
    size_t len = 0;
    while (getline(&line, &len, f) > 0) {
        parse_config_line(line, "box_path", g_box_path, sizeof(g_box_path));
    }
    rewind(f);
    while (getline(&line, &len, f) > 0) {
        parse_config_line(line, "state_dir", g_state_dir, sizeof(g_state_dir));
        char value[32] = {0};
        parse_config_line(line, "enable_network_service_control", value, sizeof(value));
        if (strcmp(value, "true") == 0) g_enable_ctr = 1;
    }
    free(line);
    fclose(f);
}

static void resolve_scripts_dir(void) {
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
            snprintf(g_scripts_dir, sizeof(g_scripts_dir), "%s", resolved);
        } else {
            snprintf(g_scripts_dir, sizeof(g_scripts_dir), "%s", candidate);
        }
    } else {
        snprintf(g_scripts_dir, sizeof(g_scripts_dir), "%s", dir);
    }
}

static int acquire_lock(void) {
    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/addr_monitor.flock", g_state_dir);
    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int open_netlink(void) {
    int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
    if (fd < 0) return -1;

    struct sockaddr_nl addr;
    memset(&addr, 0, sizeof(addr));
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int event_is_relevant(const struct nlmsghdr *nlh) {
    if (nlh->nlmsg_type != RTM_NEWADDR && nlh->nlmsg_type != RTM_DELADDR) return 0;
    if (nlh->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifaddrmsg))) return 0;

    const struct ifaddrmsg *ifa = NLMSG_DATA(nlh);
    if (ifa->ifa_family != AF_INET && ifa->ifa_family != AF_INET6) return 0;
    if (g_lo_ifindex > 0 && ifa->ifa_index == (unsigned int)g_lo_ifindex) return 0;

    int len = IFA_PAYLOAD(nlh);
    const unsigned char *addr = NULL;
    for (const struct rtattr *rta = IFA_RTA(ifa); RTA_OK(rta, len); rta = RTA_NEXT(rta, len)) {
        if (rta->rta_type == IFA_LOCAL) {
            int need = (ifa->ifa_family == AF_INET) ? 4 : 16;
            if ((int)RTA_PAYLOAD(rta) >= need) addr = RTA_DATA(rta);
            break;
        }
        if (rta->rta_type == IFA_ADDRESS && !addr) {
            int need = (ifa->ifa_family == AF_INET) ? 4 : 16;
            if ((int)RTA_PAYLOAD(rta) >= need) addr = RTA_DATA(rta);
        }
    }

    if (!addr) return 1;

    if (ifa->ifa_family == AF_INET) {
        struct in_addr in;
        memcpy(&in, addr, sizeof(in));
        if ((ntohl(in.s_addr) >> 24) == 127) return 0;
    } else {
        struct in6_addr in6;
        memcpy(&in6, addr, sizeof(in6));
        if (IN6_IS_ADDR_LOOPBACK(&in6) || IN6_IS_ADDR_LINKLOCAL(&in6)) return 0;
    }
    return 1;
}

static int handle_netlink(int fd) {
    char buf[8192];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (n == 0) return 0;

        int remaining = (int)n;
        struct nlmsghdr *nlh = (struct nlmsghdr *)buf;
        while (remaining >= (int)sizeof(*nlh)) {
            if (nlh->nlmsg_len < sizeof(*nlh) || nlh->nlmsg_len > (unsigned int)remaining) break;
            if (nlh->nlmsg_type != NLMSG_DONE && nlh->nlmsg_type != NLMSG_ERROR &&
                event_is_relevant(nlh)) {
                schedule_pending();
            }
            int step = (int)NLMSG_ALIGN(nlh->nlmsg_len);
            if (step <= 0 || step > remaining) break;
            remaining -= step;
            nlh = (struct nlmsghdr *)((char *)nlh + step);
        }
    }
}

static int spawn_sync(int stage) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        char path[PATH_MAX];
        char *argv[4];
        if (stage == 0) {
            snprintf(path, sizeof(path), "%s/net.event", g_scripts_dir);
            argv[0] = path;
            argv[1] = "w";
            argv[2] = "netlink:addr";
            argv[3] = NULL;
        } else {
            snprintf(path, sizeof(path), "%s/net.control", g_scripts_dir);
            argv[0] = path;
            argv[1] = "w";
            argv[2] = NULL;
        }
        execv(path, argv);
        _exit(127);
    }

    g_child = pid;
    g_child_stage = stage;
    return 0;
}

static void reap_child(void) {
    if (g_child <= 0) return;

    int status = 0;
    pid_t r = waitpid(g_child, &status, WNOHANG);
    if (r == 0) return;

    g_child = -1;
    if (g_child_stage == 0 && g_enable_ctr) {
        if (spawn_sync(1) == 0) return;
    }
    if (g_pending) {
        schedule_pending();
    }
}

int box_addr_main(void) {
    box_escape_app_cgroup();
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    resolve_scripts_dir();
    load_config();

    mkdir(g_state_dir, 0700);
    chmod(g_state_dir, 0700);

    int lock_fd = acquire_lock();
    if (lock_fd < 0) return 0;

    g_lo_ifindex = (int)if_nametoindex("lo");
    int netlink_fd = open_netlink();
    if (netlink_fd < 0) {
        close(lock_fd);
        return 1;
    }

    while (!g_stop) {
        reap_child();

        if (g_child < 0 && g_pending) {
            long long now = now_ms();
            if (now >= g_deadline_ms) {
                g_pending = 0;
                g_pending_since_ms = 0;
                if (spawn_sync(0) < 0) {
                    g_pending = 1;
                    g_pending_since_ms = now_ms();
                    g_deadline_ms = g_pending_since_ms + 1000;
                }
                continue;
            }
        }

        int timeout = -1;
        if (g_child > 0) {
            timeout = 100;
        } else if (g_pending) {
            long long left = g_deadline_ms - now_ms();
            if (left < 0) left = 0;
            if (left > 1000) left = 1000;
            timeout = (int)left;
        }

        struct pollfd pfd = {
            .fd = netlink_fd,
            .events = POLLIN,
        };
        int rc = poll(&pfd, 1, timeout);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc > 0) {
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            if (pfd.revents & POLLIN) {
                if (handle_netlink(netlink_fd) < 0) break;
            }
        }
    }

    if (g_child > 0) {
        kill(g_child, SIGTERM);
        waitpid(g_child, NULL, 0);
    }
    close(netlink_fd);
    close(lock_fd);
    return 0;
}
