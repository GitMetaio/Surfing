#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "net_sync.h"

#ifndef EVENTS_MODULE_DIR
#define EVENTS_MODULE_DIR "/data/adb/modules/Surfing"
#endif
#ifndef EVENTS_HOSTS_DIR
#define EVENTS_HOSTS_DIR "/data/adb/box_bll/clash/etc"
#endif
#ifndef EVENTS_NET_DIR
#define EVENTS_NET_DIR "/data/misc/net"
#endif
#ifndef EVENTS_RT_TABLES
#define EVENTS_RT_TABLES "/data/misc/net/rt_tables"
#endif

#define WATCH_RETRY_MS 1000
#define SESSION_RETRY_MS 1000
#define SESSION_FALLBACK_POLL_MS 5000
#define SESSION_DEBOUNCE_MS 500

enum target_id {
    TARGET_MODULE = 0,
    TARGET_HOSTS,
    TARGET_NET,
    TARGET_RT_TABLES,
    TARGET_COUNT,
};

typedef struct {
    const char *script;
    const char *path;
    int is_dir;
    uint32_t mask;
    int debounce_ms;
    int wd;
    int watched_once;
    int pending;
    int priority;
    long long deadline_ms;
    char event;
    char file[NAME_MAX + 1];
    pid_t child;
} watch_target_t;

static volatile sig_atomic_t g_stop = 0;

static char g_scripts_dir[PATH_MAX] = "/data/adb/box_bll/scripts";
static char g_box_path[PATH_MAX] = "/data/adb/box_bll";
static char g_run_path[PATH_MAX] = "/data/adb/box_bll/run";
static char g_state_dir[PATH_MAX] = "/dev/.surfing";
static char g_bin_name[64] = "clash";
static int g_disable_present = -1;
static int g_events_lock_fd = -1;
static int g_events_inotify_fd = -1;

static watch_target_t g_targets[TARGET_COUNT];

typedef struct {
    const char *name;
    int full_recovery;
    pid_t pid;
    unsigned long long start_time;
    int pidfd;
    int found;
    int fallback;
} session_watch_t;

static session_watch_t g_session_watches[] = {
    { .name = "system_server", .full_recovery = 1, .pidfd = -1 },
    { .name = "netd", .full_recovery = 0, .pidfd = -1 },
};
#define SESSION_WATCH_COUNT (sizeof(g_session_watches) / sizeof(g_session_watches[0]))

static pid_t g_recovery_child = -1;
static int g_session_pending_full = 0;
static int g_session_pending_net = 0;
static long long g_session_deadline_ms = 0;
static long long g_session_arm_at = 0;
static long long g_session_fallback_at = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static long long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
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

static void load_config(void) {
    char config_path[PATH_MAX];
    snprintf(config_path, sizeof(config_path), "%s/box.config", g_scripts_dir);

    FILE *f = fopen(config_path, "r");
    if (!f) return;

    char *line = NULL;
    size_t len = 0;
    while (getline(&line, &len, f) > 0) {
        parse_config_line(line, "box_path", g_box_path, sizeof(g_box_path));
        parse_config_line(line, "run_path", g_run_path, sizeof(g_run_path));
        parse_config_line(line, "bin_name", g_bin_name, sizeof(g_bin_name));
    }
    rewind(f);
    while (getline(&line, &len, f) > 0) {
        parse_config_line(line, "state_dir", g_state_dir, sizeof(g_state_dir));
    }
    free(line);
    fclose(f);
}

static int acquire_lock(void) {
    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/events_monitor.flock", g_state_dir);
    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static char mask_to_event(uint32_t mask) {
    if (mask & IN_CREATE) return 'n';
    if (mask & IN_DELETE) return 'd';
    if (mask & IN_MOVED_FROM) return 'm';
    if (mask & IN_MOVED_TO) return 'y';
    if (mask & IN_CLOSE_WRITE) return 'w';
    if (mask & IN_MODIFY) return 'c';
    if (mask & IN_ATTRIB) return 'e';
    if (mask & IN_DELETE_SELF) return 'D';
    if (mask & IN_MOVE_SELF) return 'M';
    return '?';
}

static void schedule_event(watch_target_t *target, char event, int priority, const char *file) {
    if (!target->pending || priority >= target->priority) {
        target->event = event;
        target->priority = priority;
        snprintf(target->file, sizeof(target->file), "%s", file ? file : "");
    }
    target->pending = 1;
    target->deadline_ms = now_ms() + target->debounce_ms;
}

static int module_disable_exists(void) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/disable", EVENTS_MODULE_DIR);
    return access(path, F_OK) == 0;
}

static void sync_disable_state(watch_target_t *target, int force_emit) {
    int present = module_disable_exists();
    if (g_disable_present < 0) {
        g_disable_present = present;
        if (present) schedule_event(target, 'n', 10, "disable");
        return;
    }
    if (present != g_disable_present) {
        g_disable_present = present;
        schedule_event(target, present ? 'n' : 'd', 10, "disable");
        return;
    }
    if (present && force_emit) {
        schedule_event(target, 'n', 10, "disable");
    }
}

static void close_parent_event_fds(void) {
    if (g_events_lock_fd >= 0) {
        close(g_events_lock_fd);
        g_events_lock_fd = -1;
    }
    if (g_events_inotify_fd >= 0) {
        close(g_events_inotify_fd);
        g_events_inotify_fd = -1;
    }
    for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
        if (g_session_watches[i].pidfd >= 0) {
            close(g_session_watches[i].pidfd);
            g_session_watches[i].pidfd = -1;
        }
    }
}

static int spawn_handler(int target_idx, watch_target_t *target) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_IGN);
        close_parent_event_fds();

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        if (target_idx == TARGET_NET) {
            int rc = box_net_sync_run(g_scripts_dir, 0);
            _exit(rc == 0 ? 0 : 1);
        }

        if (target_idx == TARGET_RT_TABLES) {
            if (!box_net_control_needed(g_scripts_dir)) {
                _exit(0);
            }
        }

        if (!target->script || !target->script[0]) {
            _exit(1);
        }
        signal(SIGPIPE, SIG_DFL);

        char script_path[PATH_MAX];
        snprintf(script_path, sizeof(script_path), "%s/%s", g_scripts_dir, target->script);
        char event_buf[2] = { target->event ? target->event : '?', '\0' };
        char *argv[5];

        argv[0] = script_path;
        argv[1] = event_buf;
        argv[2] = (char *)target->path;
        if (target->is_dir) {
            argv[3] = target->file;
            argv[4] = NULL;
        } else {
            argv[3] = NULL;
        }
        execv(script_path, argv);
        _exit(127);
    }

    target->child = pid;
    return 0;
}

static void reap_children(void) {
    for (int i = 0; i < TARGET_COUNT; i++) {
        watch_target_t *target = &g_targets[i];
        if (target->child <= 0) continue;
        int status = 0;
        pid_t r = waitpid(target->child, &status, WNOHANG);
        if (r == 0) continue;
        target->child = -1;
        if (target->pending) {
            target->deadline_ms = now_ms() + target->debounce_ms;
        }
    }
}

static int has_pending_work(void) {
    for (int i = 0; i < TARGET_COUNT; i++) {
        if (g_targets[i].child > 0 || g_targets[i].pending) return 1;
    }
    return 0;
}

static int any_child_running(void) {
    for (int i = 0; i < TARGET_COUNT; i++) {
        if (g_targets[i].child > 0) return 1;
    }
    return 0;
}

static void ensure_watches(int inotify_fd, int *missing) {
    *missing = 0;
    for (int i = 0; i < TARGET_COUNT; i++) {
        watch_target_t *target = &g_targets[i];
        if (target->wd >= 0) continue;
        int wd = inotify_add_watch(inotify_fd, target->path, target->mask);
        if (wd < 0) {
            *missing = 1;
            continue;
        }
        target->wd = wd;
        if (target->watched_once) {
            if (i == TARGET_RT_TABLES) {
                schedule_event(target, 'w', 10, "");
            } else if (i == TARGET_MODULE) {
                sync_disable_state(target, 1);
            } else if (i == TARGET_HOSTS) {
                if (!box_watchers_alive(g_scripts_dir)) {
                    schedule_event(target, 'e', 1, "");
                }
            } else {
                schedule_event(target, 'w', 10, "");
            }
        } else if (i == TARGET_MODULE) {
            sync_disable_state(target, 0);
        }
        target->watched_once = 1;
    }
}

static watch_target_t *target_by_wd(int wd) {
    for (int i = 0; i < TARGET_COUNT; i++) {
        if (g_targets[i].wd == wd) return &g_targets[i];
    }
    return NULL;
}

static void handle_target_event(int idx, watch_target_t *target, uint32_t mask, const char *name) {
    if (mask & (IN_DELETE_SELF | IN_MOVE_SELF)) {
        target->wd = -1;
        return;
    }

    char event = mask_to_event(mask);
    if (event == '?') return;

    if (idx == TARGET_MODULE) {
        if (strcmp(name, "disable") == 0) {
            if (mask & (IN_CREATE | IN_MOVED_TO)) {
                g_disable_present = 1;
                schedule_event(target, 'n', 10, "disable");
            } else if (mask & (IN_DELETE | IN_MOVED_FROM)) {
                g_disable_present = 0;
                schedule_event(target, 'd', 10, "disable");
            } else if (mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB)) {
                sync_disable_state(target, 0);
            }
            return;
        }
        if (!box_watchers_alive(g_scripts_dir)) {
            schedule_event(target, event, 1, name);
        }
        return;
    }

    if (idx == TARGET_HOSTS) {
        if (strcmp(name, "hosts") == 0) {
            if (mask & IN_DELETE) {
                schedule_event(target, 'd', 10, "hosts");
            } else if (mask & IN_MOVED_FROM) {
                schedule_event(target, 'm', 10, "hosts");
            } else if (mask & (IN_CREATE | IN_MOVED_TO)) {
                schedule_event(target, 'n', 10, "hosts");
            } else if (mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB)) {
                schedule_event(target, 'c', 10, "hosts");
            }
            return;
        }
        if (!box_watchers_alive(g_scripts_dir)) {
            schedule_event(target, event, 1, name);
        }
        return;
    }

    if (idx == TARGET_NET) {
        if (event == 'w') {
            schedule_event(target, 'w', 10, name);
        }
        return;
    }

    if (idx == TARGET_RT_TABLES) {
        if (event == 'w') {
            schedule_event(target, 'w', 10, "");
        }
    }
}

static int handle_inotify(int inotify_fd) {
    char buf[16384] __attribute__((aligned(__alignof__(struct inotify_event))));
    for (;;) {
        ssize_t n = read(inotify_fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (n == 0) return 0;

        for (char *ptr = buf; ptr < buf + n; ) {
            const struct inotify_event *ev = (const struct inotify_event *)ptr;
            ptr += sizeof(*ev) + ev->len;

            if (ev->mask & IN_Q_OVERFLOW) {
                sync_disable_state(&g_targets[TARGET_MODULE], 1);
                if (!box_watchers_alive(g_scripts_dir)) {
                    schedule_event(&g_targets[TARGET_HOSTS], 'e', 1, "");
                }
                schedule_event(&g_targets[TARGET_NET], 'w', 10, "");
                schedule_event(&g_targets[TARGET_RT_TABLES], 'w', 10, "");
                continue;
            }
            if (ev->mask & IN_IGNORED) {
                watch_target_t *target = target_by_wd(ev->wd);
                if (target) target->wd = -1;
                continue;
            }

            watch_target_t *target = target_by_wd(ev->wd);
            if (!target) continue;
            handle_target_event((int)(target - g_targets), target, ev->mask, ev->len ? ev->name : "");
        }
    }
}

static void init_targets(void) {
    const uint32_t dir_mask =
        IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
        IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    const uint32_t file_mask = IN_CLOSE_WRITE | IN_DELETE_SELF | IN_MOVE_SELF;

    memset(g_targets, 0, sizeof(g_targets));

    g_targets[TARGET_MODULE] = (watch_target_t){
        .script = "box.event",
        .path = EVENTS_MODULE_DIR,
        .is_dir = 1,
        .mask = dir_mask,
        .debounce_ms = 30,
        .wd = -1,
        .child = -1,
    };
    g_targets[TARGET_HOSTS] = (watch_target_t){
        .script = "box.event",
        .path = EVENTS_HOSTS_DIR,
        .is_dir = 1,
        .mask = dir_mask,
        .debounce_ms = 100,
        .wd = -1,
        .child = -1,
    };
    g_targets[TARGET_NET] = (watch_target_t){
        .script = NULL,
        .path = EVENTS_NET_DIR,
        .is_dir = 1,
        .mask = file_mask,
        .debounce_ms = 100,
        .wd = -1,
        .child = -1,
    };
    g_targets[TARGET_RT_TABLES] = (watch_target_t){
        .script = "net.control",
        .path = EVENTS_RT_TABLES,
        .is_dir = 0,
        .mask = file_mask,
        .debounce_ms = 100,
        .wd = -1,
        .child = -1,
    };
}

static int is_pid_name(const char *s) {
    if (!s || !s[0]) return 0;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
    }
    return 1;
}

static int read_proc_comm(pid_t pid, char *out, size_t out_size) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(out, (int)out_size, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r')) {
        out[--len] = '\0';
    }
    return 0;
}

static int read_proc_start_time(pid_t pid, unsigned long long *out) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char buf[1024];
    if (!fgets(buf, sizeof(buf), f)) {
        fclose(f);
        return -1;
    }
    fclose(f);

    char *rparen = strrchr(buf, ')');
    if (!rparen) return -1;
    char *saveptr = NULL;
    char *token = NULL;
    for (int idx = 0; idx <= 19; idx++) {
        token = strtok_r(idx == 0 ? rparen + 1 : NULL, " ", &saveptr);
        if (!token) return -1;
        if (idx == 0 && (token[0] == 'Z' || token[0] == 'X')) return -1;
    }
    char *end = NULL;
    unsigned long long value = strtoull(token, &end, 10);
    if (!end || end == token) return -1;
    *out = value;
    return 0;
}

static int read_proc_cmdline_arg0(pid_t pid, char *out, size_t out_size) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(out, 1, out_size - 1, f);
    fclose(f);
    if (n == 0) return -1;
    out[n] = '\0';
    if (strnlen(out, n) == 0) return -1;
    return 0;
}

static int proc_matches_name(pid_t pid, const char *name) {
    char arg[256];
    if (read_proc_cmdline_arg0(pid, arg, sizeof(arg)) == 0) {
        char *base = strrchr(arg, '/');
        base = base ? base + 1 : arg;
        if (strcmp(base, name) == 0) return 1;
    }

    char comm[64];
    if (read_proc_comm(pid, comm, sizeof(comm)) == 0 && strcmp(comm, name) == 0) {
        return 1;
    }
    return 0;
}

static pid_t find_proc_pid_by_comm(const char *name, unsigned long long *start_time) {
    DIR *dir = opendir("/proc");
    if (!dir) return 0;

    pid_t found = 0;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        if (!is_pid_name(entry->d_name)) continue;
        pid_t pid = (pid_t)atoi(entry->d_name);
        if (pid <= 0) continue;
        if (!proc_matches_name(pid, name)) continue;

        unsigned long long start = 0;
        if (read_proc_start_time(pid, &start) != 0) continue;
        if (start_time) *start_time = start;
        found = pid;
        break;
    }
    closedir(dir);
    return found;
}

static int open_pidfd(pid_t pid) {
#if defined(SYS_pidfd_open)
    return (int)syscall(SYS_pidfd_open, pid, 0);
#elif defined(__NR_pidfd_open)
    return (int)syscall(__NR_pidfd_open, pid, 0);
#else
    return (int)syscall(434, pid, 0);
#endif
}

static int arm_session_watch(session_watch_t *watch) {
    if (watch->found) return 0;
    unsigned long long start = 0;
    pid_t pid = find_proc_pid_by_comm(watch->name, &start);
    if (pid <= 0) return -1;

    int fd = open_pidfd(pid);
    watch->pid = pid;
    watch->start_time = start;
    watch->pidfd = fd;
    watch->fallback = (fd < 0);
    watch->found = 1;
    return 0;
}

static int session_proc_alive(const session_watch_t *watch) {
    unsigned long long start = 0;
    if (read_proc_start_time(watch->pid, &start) != 0) return 0;
    return start == watch->start_time;
}

static void clear_session_watch(session_watch_t *watch) {
    if (watch->pidfd >= 0) close(watch->pidfd);
    watch->pidfd = -1;
    watch->pid = 0;
    watch->start_time = 0;
    watch->found = 0;
    watch->fallback = 0;
}

static void note_session_exit(size_t idx) {
    session_watch_t *watch = &g_session_watches[idx];
    if (!watch->found) return;
    clear_session_watch(watch);
    if (watch->full_recovery) {
        g_session_pending_full = 1;
        g_session_pending_net = 0;
    } else if (!g_session_pending_full) {
        g_session_pending_net = 1;
    }
    long long now = now_ms();
    g_session_deadline_ms = now + SESSION_DEBOUNCE_MS;
    g_session_arm_at = now + SESSION_RETRY_MS;
    g_session_fallback_at = 0;
}

static pid_t spawn_recovery(const char *mode) {
    pid_t pid = fork();
    if (pid != 0) return pid;

    setsid();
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

    char script[PATH_MAX];
    snprintf(script, sizeof(script), "%s/box.recover", g_scripts_dir);
    char *argv[3];
    argv[0] = script;
    argv[1] = (char *)mode;
    argv[2] = NULL;
    execv(script, argv);
    _exit(127);
}

static void reap_recovery_child(void) {
    if (g_recovery_child <= 0) return;
    int status = 0;
    if (waitpid(g_recovery_child, &status, WNOHANG) == g_recovery_child) {
        g_recovery_child = -1;
    }
}

static int self_in_app_cgroup(void) {
    FILE *f = fopen("/proc/self/cgroup", "r");
    if (!f) return 0;
    char line[512];
    int in_apps = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "/apps") || strstr(line, "/uid_")) {
            in_apps = 1;
            break;
        }
    }
    fclose(f);
    return in_apps;
}

void box_escape_app_cgroup(void) {
    if (!self_in_app_cgroup()) return;
    char pidbuf[32];
    int len = snprintf(pidbuf, sizeof(pidbuf), "%d\n", (int)getpid());
    if (len <= 0) return;
    const char *targets[] = {
        "/sys/fs/cgroup/cgroup.procs",
        "/dev/memcg/cgroup.procs",
    };
    for (size_t i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        int fd = open(targets[i], O_WRONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t ignored = write(fd, pidbuf, (size_t)len);
        (void)ignored;
        close(fd);
        if (!self_in_app_cgroup()) return;
    }
}

int box_events_main(void) {
    box_escape_app_cgroup();
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    resolve_scripts_dir();
    load_config();
    init_targets();

    mkdir(g_state_dir, 0700);
    chmod(g_state_dir, 0700);

    int lock_fd = acquire_lock();
    if (lock_fd < 0) return 0;
    g_events_lock_fd = lock_fd;

    int inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd < 0) {
        close(lock_fd);
        g_events_lock_fd = -1;
        return 1;
    }
    g_events_inotify_fd = inotify_fd;

    int missing = 0;
    ensure_watches(inotify_fd, &missing);
    long long next_watch_retry = now_ms() + WATCH_RETRY_MS;
    g_session_arm_at = 0;
    g_session_fallback_at = 0;

    while (!g_stop) {
        reap_children();
        reap_recovery_child();

        long long now = now_ms();
        for (int i = 0; i < TARGET_COUNT; i++) {
            watch_target_t *target = &g_targets[i];
            if (target->child < 0 && target->pending && now >= target->deadline_ms) {
                target->pending = 0;
                if (spawn_handler(i, target) < 0) {
                    target->pending = 1;
                    target->deadline_ms = now + WATCH_RETRY_MS;
                }
            }
        }

        if (g_session_arm_at >= 0 && now >= g_session_arm_at) {
            int session_missing = 0;
            for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
                if (!g_session_watches[i].found &&
                    arm_session_watch(&g_session_watches[i]) != 0) {
                    session_missing = 1;
                }
            }
            g_session_arm_at = session_missing ? now + SESSION_RETRY_MS : -1;
        }

        int session_fallback_armed = 0;
        for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
            if (g_session_watches[i].found && g_session_watches[i].fallback) {
                session_fallback_armed = 1;
                break;
            }
        }
        if (session_fallback_armed) {
            if (g_session_fallback_at <= 0) {
                g_session_fallback_at = now + SESSION_FALLBACK_POLL_MS;
            }
            if (now >= g_session_fallback_at) {
                for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
                    session_watch_t *watch = &g_session_watches[i];
                    if (watch->found && watch->fallback && !session_proc_alive(watch)) {
                        note_session_exit(i);
                    }
                }
                g_session_fallback_at = now + SESSION_FALLBACK_POLL_MS;
            }
        } else {
            g_session_fallback_at = 0;
        }

        if ((g_session_pending_full || g_session_pending_net) && now >= g_session_deadline_ms) {
            if (g_session_pending_full) {
                pid_t recovery = spawn_recovery("full");
                if (recovery >= 0) {
                    g_session_pending_full = 0;
                    g_session_pending_net = 0;
                    g_stop = 1;
                } else {
                    g_session_deadline_ms = now + SESSION_RETRY_MS;
                }
            } else if (g_session_pending_net) {
                if (g_recovery_child > 0) {
                    g_session_deadline_ms = now + 200;
                } else {
                    pid_t recovery = spawn_recovery("netd");
                    if (recovery >= 0) {
                        g_recovery_child = recovery;
                        g_session_pending_net = 0;
                        g_session_arm_at = now + SESSION_RETRY_MS;
                    } else {
                        g_session_deadline_ms = now + SESSION_RETRY_MS;
                    }
                }
            }
        }

        int need_retry = 0;
        for (int i = 0; i < TARGET_COUNT; i++) {
            if (g_targets[i].wd < 0) {
                need_retry = 1;
                break;
            }
        }
        if (need_retry && now >= next_watch_retry) {
            ensure_watches(inotify_fd, &missing);
            next_watch_retry = now + WATCH_RETRY_MS;
        }

        int timeout = -1;
        for (int i = 0; i < TARGET_COUNT; i++) {
            watch_target_t *target = &g_targets[i];
            if (target->child < 0 && target->pending) {
                long long left = target->deadline_ms - now_ms();
                if (left < 0) left = 0;
                if (left > 1000) left = 1000;
                if (timeout < 0 || left < timeout) timeout = (int)left;
            }
        }
        if (any_child_running() && (timeout < 0 || timeout > 100)) timeout = 100;
        if (g_recovery_child > 0 && (timeout < 0 || timeout > 100)) timeout = 100;
        if (need_retry && (timeout < 0 || timeout > WATCH_RETRY_MS)) timeout = WATCH_RETRY_MS;

        if (g_session_arm_at >= 0) {
            long long left = g_session_arm_at - now_ms();
            if (left < 0) left = 0;
            if (left > SESSION_RETRY_MS) left = SESSION_RETRY_MS;
            if (timeout < 0 || left < timeout) timeout = (int)left;
        }
        if (g_session_fallback_at > 0) {
            long long left = g_session_fallback_at - now_ms();
            if (left < 0) left = 0;
            if (left > SESSION_FALLBACK_POLL_MS) left = SESSION_FALLBACK_POLL_MS;
            if (timeout < 0 || left < timeout) timeout = (int)left;
        }
        if (g_session_pending_full || g_session_pending_net) {
            long long left = g_session_deadline_ms - now_ms();
            if (left < 0) left = 0;
            if (left > 1000) left = 1000;
            if (timeout < 0 || left < timeout) timeout = (int)left;
        }

        struct pollfd pfds[1 + SESSION_WATCH_COUNT];
        int session_poll_idx[SESSION_WATCH_COUNT];
        for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) session_poll_idx[i] = -1;
        int nfds = 0;
        pfds[nfds].fd = inotify_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        int inotify_idx = nfds++;
        for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
            if (g_session_watches[i].found && g_session_watches[i].pidfd >= 0) {
                session_poll_idx[i] = nfds;
                pfds[nfds].fd = g_session_watches[i].pidfd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                nfds++;
            }
        }

        int rc = poll(pfds, (nfds_t)nfds, timeout);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc > 0) {
            if (pfds[inotify_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) break;
            if (pfds[inotify_idx].revents & POLLIN) {
                if (handle_inotify(inotify_fd) < 0) break;
            }
            for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
                int idx = session_poll_idx[i];
                if (idx >= 0 &&
                    (pfds[idx].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
                    note_session_exit(i);
                }
            }
        }
    }

    for (size_t i = 0; i < SESSION_WATCH_COUNT; i++) {
        clear_session_watch(&g_session_watches[i]);
    }
    if (has_pending_work()) {
        for (int i = 0; i < TARGET_COUNT; i++) {
            if (g_targets[i].child > 0) {
                kill(g_targets[i].child, SIGTERM);
                waitpid(g_targets[i].child, NULL, 0);
                g_targets[i].child = -1;
            }
        }
    }
    close(inotify_fd);
    g_events_inotify_fd = -1;
    close(lock_fd);
    g_events_lock_fd = -1;
    return 0;
}

#define GUARD_IDLE_MS 500
#define GUARD_FALLBACK_POLL_MS 1000

static int guard_acquire_lock(void) {
    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/guard_monitor.flock", g_state_dir);
    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int guard_core_alive(pid_t pid, unsigned long long start_time) {
    unsigned long long start = 0;
    if (read_proc_start_time(pid, &start) != 0) return 0;
    return start == start_time;
}

#define GUARD_STARTUP_GRACE_MS 2000

static int guard_phase_active(void) {
    char path[PATH_MAX], value[32];
    snprintf(path, sizeof(path), "%s/iptables.phase", g_state_dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char *line = fgets(value, sizeof(value), f);
    fclose(f);
    if (!line) return 0;
    size_t len = strlen(value);
    while (len > 0 && (value[len - 1] == '\n' || value[len - 1] == '\r')) value[--len] = '\0';
    return strcmp(value, "stopped") != 0;
}

static int guard_phase_stopped(void) {
    char path[PATH_MAX], value[32];
    snprintf(path, sizeof(path), "%s/iptables.phase", g_state_dir);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char *line = fgets(value, sizeof(value), f);
    fclose(f);
    if (!line) return 0;
    size_t len = strlen(value);
    while (len > 0 && (value[len - 1] == '\n' || value[len - 1] == '\r')) value[--len] = '\0';
    return strcmp(value, "stopped") == 0;
}

static int guard_consume_expected_stop(pid_t exited_pid) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/core.expected_stop", g_state_dir);
    if (access(path, F_OK) != 0) return 0;

    int marker_pid = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%d", &marker_pid) != 1) marker_pid = 0;
        fclose(f);
    }
    unlink(path);
    return marker_pid > 0 && marker_pid == (int)exited_pid;
}

static void guard_log(const char *level, const char *fmt, ...) {
    char log_path[PATH_MAX];
    snprintf(log_path, sizeof(log_path), "%s/run.log", g_run_path);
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

static int guard_run_script(const char *script_name, const char *arg) {
    char script[PATH_MAX];
    snprintf(script, sizeof(script), "%s/%s", g_scripts_dir, script_name);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);

        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }

        char log_path[PATH_MAX];
        snprintf(log_path, sizeof(log_path), "%s/run.log", g_run_path);
        int out_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (out_fd >= 0) {
            dup2(out_fd, STDOUT_FILENO);
            if (out_fd > STDERR_FILENO) close(out_fd);
        }
        snprintf(log_path, sizeof(log_path), "%s/run_error.log", g_run_path);
        int err_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (err_fd >= 0) {
            dup2(err_fd, STDERR_FILENO);
            if (err_fd > STDERR_FILENO) close(err_fd);
        }

        execl(script, script, arg, (char *)NULL);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static int guard_cleanup_rules(void) {
    return guard_run_script("box.iptables", "disable");
}

static int guard_enable_rules(void) {
    return guard_run_script("box.iptables", "enable");
}

static int guard_start_core(void) {
    return guard_run_script("box.service", "start");
}

static int guard_module_disabled(void) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/disable", EVENTS_MODULE_DIR);
    return access(path, F_OK) == 0;
}

#define GUARD_RESTART_WINDOW_MS 60000
#define GUARD_MAX_RESTARTS 3

static void guard_sync_app_state(void) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        setsid();
        pid_t grandchild = fork();
        if (grandchild != 0) _exit(0);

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

        char script[PATH_MAX];
        snprintf(script, sizeof(script), "%s/box.appstate", g_scripts_dir);
        execl(script, script, "update", (char *)NULL);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return;
    }
}

static int guard_restart_core(int restore_rules, long long *restart_times, int *restart_next) {
    long long now = now_ms();
    int recent = 0;
    for (int i = 0; i < GUARD_MAX_RESTARTS; i++) {
        if (restart_times[i] > 0 && now - restart_times[i] < GUARD_RESTART_WINDOW_MS) {
            recent++;
        }
    }
    if (recent >= GUARD_MAX_RESTARTS) {
        guard_log("Warn", "%s core exited repeatedly, automatic restart paused.", g_bin_name);
        return -1;
    }
    restart_times[*restart_next] = now;
    *restart_next = (*restart_next + 1) % GUARD_MAX_RESTARTS;

    guard_log("Info", "Starting %s core automatically.", g_bin_name);
    int rc = guard_start_core();
    if (rc != 0) {
        guard_log("Error", "%s core automatic restart failed, exit code %d.", g_bin_name, rc);
        return -1;
    }

    unsigned long long start = 0;
    pid_t new_pid = find_proc_pid_by_comm(g_bin_name, &start);
    if (new_pid <= 0) {
        guard_log("Error", "%s core did not stay running after restart.", g_bin_name);
        return -1;
    }
    guard_log("Info", "%s core running again, PID %d.", g_bin_name, (int)new_pid);

    if (restore_rules) {
        int erc = guard_enable_rules();
        if (erc != 0) {
            guard_log("Error", "%s core running again, but firewall rule rebuild failed, exit code %d.", g_bin_name, erc);
            return -1;
        }
        pid_t active_pid = find_proc_pid_by_comm(g_bin_name, &start);
        if (active_pid <= 0) {
            guard_log("Warn", "%s core exited during firewall rule rebuild, cleaning up rules.", g_bin_name);
            int drc = guard_cleanup_rules();
            if (drc == 0) {
                guard_log("Info", "Network restored to default routing.");
            } else {
                guard_log("Error", "Failed to clear residual firewall rules, exit code %d.", drc);
            }
            return -1;
        }
        guard_log("Info", "Service auto recovery complete, %s core PID %d.", g_bin_name, (int)active_pid);
    }
    guard_sync_app_state();
    return 0;
}

int box_guard_main(void) {
    box_escape_app_cgroup();
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    resolve_scripts_dir();
    load_config();
    setenv("TZ", "Asia/Shanghai", 1);
    tzset();

    mkdir(g_state_dir, 0700);
    chmod(g_state_dir, 0700);
    mkdir(g_run_path, 0755);

    int lock_fd = guard_acquire_lock();
    if (lock_fd < 0) return 0;

    pid_t core_pid = 0;
    unsigned long long core_start = 0;
    int core_pidfd = -1;
    long long startup_check_at = now_ms() + GUARD_STARTUP_GRACE_MS;
    int startup_checked = 0;
    long long restart_times[GUARD_MAX_RESTARTS] = {0};
    int restart_next = 0;

    while (!g_stop) {
        if (core_pid <= 0) {
            unsigned long long start = 0;
            pid_t pid = find_proc_pid_by_comm(g_bin_name, &start);
            if (pid > 0) {
                startup_checked = 1;
                core_pid = pid;
                core_start = start;
                core_pidfd = open_pidfd(pid);
                continue;
            }
            if (!startup_checked && now_ms() >= startup_check_at) {
                startup_checked = 1;
                char manual_path[PATH_MAX], marker_path[PATH_MAX];
                snprintf(manual_path, sizeof(manual_path), "%s/manual", g_box_path);
                snprintf(marker_path, sizeof(marker_path), "%s/core.expected_stop", g_state_dir);
                if (access(marker_path, F_OK) == 0) {
                    unlink(marker_path);
                } else if (access(manual_path, F_OK) != 0 && guard_phase_active()) {
                    guard_log("Warn", "%s core not found with active firewall rules, starting automatic recovery.", g_bin_name);
                    int rc = guard_cleanup_rules();
                    if (rc == 0) {
                        guard_log("Info", "Network restored to default routing.");
                        if (guard_module_disabled()) {
                            guard_log("Info", "Module disabled, skipping %s core automatic restart.", g_bin_name);
                        } else {
                            guard_restart_core(1, restart_times, &restart_next);
                        }
                    } else {
                        guard_log("Error", "Failed to clear residual firewall rules, exit code %d.", rc);
                    }
                }
            }
            poll(NULL, 0, GUARD_IDLE_MS);
            continue;
        }

        int exited = 0;
        if (core_pidfd >= 0) {
            struct pollfd pfd = {
                .fd = core_pidfd,
                .events = POLLIN,
                .revents = 0,
            };
            int rc = poll(&pfd, 1, -1);
            if (rc < 0) {
                if (errno == EINTR) continue;
                exited = 1;
            } else if (rc > 0) {
                exited = 1;
            }
        } else {
            poll(NULL, 0, GUARD_FALLBACK_POLL_MS);
            if (!guard_core_alive(core_pid, core_start)) exited = 1;
        }

        if (g_stop) break;
        if (!exited) continue;

        pid_t exited_pid = core_pid;
        if (core_pidfd >= 0) close(core_pidfd);
        core_pid = 0;
        core_start = 0;
        core_pidfd = -1;

        if (guard_consume_expected_stop(exited_pid)) continue;

        unsigned long long new_start = 0;
        if (find_proc_pid_by_comm(g_bin_name, &new_start) > 0) continue;

        char manual_path[PATH_MAX];
        snprintf(manual_path, sizeof(manual_path), "%s/manual", g_box_path);
        if (access(manual_path, F_OK) == 0) continue;

        int rules_stopped = guard_phase_stopped();
        guard_log("Warn", "%s core exited, PID %d, starting automatic recovery.", g_bin_name, (int)exited_pid);
        int cleanup_ok = 1;
        if (!rules_stopped) {
            int rc = guard_cleanup_rules();
            if (rc == 0) {
                guard_log("Info", "Network restored to default routing.");
            } else {
                guard_log("Error", "Failed to clear firewall rules after %s core exit, exit code %d.", g_bin_name, rc);
                cleanup_ok = 0;
            }
        }
        if (!cleanup_ok) continue;

        if (guard_module_disabled()) {
            guard_log("Info", "Module disabled, skipping %s core automatic restart.", g_bin_name);
            continue;
        }
        guard_restart_core(rules_stopped ? 0 : 1, restart_times, &restart_next);
    }

    if (core_pidfd >= 0) close(core_pidfd);
    close(lock_fd);
    return 0;
}
