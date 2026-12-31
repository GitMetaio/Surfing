#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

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
static char g_state_dir[PATH_MAX] = "/dev/.surfing";

static watch_target_t g_targets[TARGET_COUNT];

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
    int fd = open(lock_path, O_CREAT | O_RDWR, 0600);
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

static int spawn_handler(watch_target_t *target) {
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
            } else if (i == TARGET_MODULE || i == TARGET_HOSTS) {
                schedule_event(target, 'e', 1, "");
            } else {
                schedule_event(target, 'w', 10, "");
            }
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
                schedule_event(target, 'n', 10, "disable");
            } else if (mask & (IN_DELETE | IN_MOVED_FROM)) {
                schedule_event(target, 'd', 10, "disable");
            }
            return;
        }
        schedule_event(target, event, 1, name);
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
        schedule_event(target, event, 1, name);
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
                schedule_event(&g_targets[TARGET_MODULE], 'e', 1, "");
                schedule_event(&g_targets[TARGET_HOSTS], 'e', 1, "");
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
        .script = "box.inotify",
        .path = EVENTS_MODULE_DIR,
        .is_dir = 1,
        .mask = dir_mask,
        .debounce_ms = 30,
        .wd = -1,
        .child = -1,
    };
    g_targets[TARGET_HOSTS] = (watch_target_t){
        .script = "box.inotify",
        .path = EVENTS_HOSTS_DIR,
        .is_dir = 1,
        .mask = dir_mask,
        .debounce_ms = 100,
        .wd = -1,
        .child = -1,
    };
    g_targets[TARGET_NET] = (watch_target_t){
        .script = "net.inotify",
        .path = EVENTS_NET_DIR,
        .is_dir = 1,
        .mask = file_mask,
        .debounce_ms = 100,
        .wd = -1,
        .child = -1,
    };
    g_targets[TARGET_RT_TABLES] = (watch_target_t){
        .script = "ctr.inotify",
        .path = EVENTS_RT_TABLES,
        .is_dir = 0,
        .mask = file_mask,
        .debounce_ms = 100,
        .wd = -1,
        .child = -1,
    };
}

int box_events_main(void) {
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

    int inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inotify_fd < 0) {
        close(lock_fd);
        return 1;
    }

    int missing = 0;
    ensure_watches(inotify_fd, &missing);
    long long next_watch_retry = now_ms() + WATCH_RETRY_MS;

    while (!g_stop) {
        reap_children();

        long long now = now_ms();
        for (int i = 0; i < TARGET_COUNT; i++) {
            watch_target_t *target = &g_targets[i];
            if (target->child < 0 && target->pending && now >= target->deadline_ms) {
                target->pending = 0;
                if (spawn_handler(target) < 0) {
                    target->pending = 1;
                    target->deadline_ms = now + WATCH_RETRY_MS;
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
        if (need_retry && (timeout < 0 || timeout > WATCH_RETRY_MS)) timeout = WATCH_RETRY_MS;

        struct pollfd pfd = {
            .fd = inotify_fd,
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
                if (handle_inotify(inotify_fd) < 0) break;
            }
        }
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
    close(lock_fd);
    return 0;
}
