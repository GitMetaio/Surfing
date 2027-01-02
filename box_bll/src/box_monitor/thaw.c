#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <sys/system_properties.h>
#else
#ifndef PROP_VALUE_MAX
#define PROP_VALUE_MAX 92
#endif
static int __system_property_get(const char *name, char *value) {
    const char *v = getenv(name);
    if (!v) {
        if (value) value[0] = '\0';
        return 0;
    }
    int n = snprintf(value, PROP_VALUE_MAX, "%s", v);
    return n < PROP_VALUE_MAX ? n : PROP_VALUE_MAX - 1;
}
#endif

#ifndef WAKE_CONFIG_PATH
#define WAKE_CONFIG_PATH "/data/adb/box_bll/scripts/box.config"
#endif
#ifndef WAKE_PROC_ROOT
#define WAKE_PROC_ROOT "/proc"
#endif
#ifndef WAKE_CGROUP_APPS
#define WAKE_CGROUP_APPS "/sys/fs/cgroup/apps"
#endif

#define POLL_INTERVAL_MS 500
#ifndef LOG_INTERVAL_SECONDS
#define LOG_INTERVAL_SECONDS 60
#endif
#ifndef WAKE_LOCK_PATH
#define WAKE_LOCK_PATH "/sys/power/wake_lock"
#endif
#ifndef WAKE_UNLOCK_PATH
#define WAKE_UNLOCK_PATH "/sys/power/wake_unlock"
#endif
#define WAKE_LOCK_SECONDS 3
#ifndef WAKE_LOCK_NAME
#define WAKE_LOCK_NAME "surfing_thaw"
#endif

typedef struct {
    long long uid;
    uint64_t sum;
} sum_entry;

typedef struct {
    uint64_t inode;
    long long uid;
    uint64_t rx;
} sock_state;

typedef struct {
    long long uid;
    uint64_t prev;
    long long last_thaw;
    long long last_log;
    int seen;
    int used;
    int suppressed_logs;
} uid_state;

typedef struct {
    long long uid;
    uint64_t prev;
    uint64_t sum;
} thaw_candidate;

static volatile sig_atomic_t g_stop = 0;

static char g_box_path[PATH_MAX] = "/data/adb/box_bll";
static char g_run_path[PATH_MAX] = "/data/adb/box_bll/run";
static char g_state_dir[PATH_MAX] = "/dev/.surfing";
static char g_pid_path[PATH_MAX];
static int g_wake_lock_active = 0;
static long long g_wake_lock_expire_ms = 0;

static sum_entry *g_sums;
static size_t g_sums_count;
static size_t g_sums_cap;

static uid_state *g_states;
static size_t g_states_count;
static size_t g_states_cap;

static thaw_candidate *g_cands;
static size_t g_cands_count;
static size_t g_cands_cap;

static sock_state *g_sock_prev;
static size_t g_sock_prev_cap;
static sock_state *g_sock_curr;
static size_t g_sock_curr_cap;
static size_t g_sock_curr_count;

static long long *g_triggers;
static size_t g_triggers_count;
static size_t g_triggers_cap;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static long long boot_millis(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static long long boot_seconds(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return 0;
    return (long long)ts.tv_sec;
}

static void sleep_until_ms(long long deadline_ms) {
    while (!g_stop) {
        long long now = boot_millis();
        long long remain = deadline_ms - now;
        if (remain <= 0) break;

        struct timespec target;
        target.tv_sec = (time_t)(deadline_ms / 1000);
        target.tv_nsec = (long)((deadline_ms % 1000) * 1000000);
        int rc = clock_nanosleep(CLOCK_BOOTTIME, TIMER_ABSTIME, &target, NULL);
        if (rc == 0) break;
        if (rc == EINTR) continue;

        struct timespec req;
        req.tv_sec = (time_t)(remain / 1000);
        req.tv_nsec = (long)((remain % 1000) * 1000000);
        if (nanosleep(&req, NULL) == 0) break;
        if (errno != EINTR) break;
    }
}

static int write_wake_lock_file(const char *path) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    char buf[96];
    int n = snprintf(buf, sizeof(buf), "%s\n", WAKE_LOCK_NAME);
    if (n <= 0 || (size_t)n >= sizeof(buf)) {
        close(fd);
        return -1;
    }

    size_t off = 0;
    while (off < (size_t)n) {
        ssize_t w = write(fd, buf + off, (size_t)n - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (w == 0) break;
        off += (size_t)w;
    }
    int ok = (off == (size_t)n);
    close(fd);
    return ok ? 0 : -1;
}

static void maybe_release_wake_lock(int force) {
    if (!g_wake_lock_active) return;
    if (!force && boot_millis() < g_wake_lock_expire_ms) return;

    int attempts = force ? 3 : 1;
    for (int i = 0; i < attempts; i++) {
        if (write_wake_lock_file(WAKE_UNLOCK_PATH) == 0) {
            g_wake_lock_active = 0;
            g_wake_lock_expire_ms = 0;
            return;
        }
        if (i + 1 < attempts) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 20 * 1000 * 1000 };
            nanosleep(&ts, NULL);
        }
    }
    if (!force) {
        g_wake_lock_expire_ms = boot_millis() + POLL_INTERVAL_MS;
    }
}

static void hold_wake_lock_briefly(void) {
    long long expire_ms = boot_millis() + (long long)WAKE_LOCK_SECONDS * 1000;

    if (g_wake_lock_active) {
        if (expire_ms > g_wake_lock_expire_ms) {
            g_wake_lock_expire_ms = expire_ms;
        }
        return;
    }

    if (write_wake_lock_file(WAKE_LOCK_PATH) == 0) {
        g_wake_lock_active = 1;
        g_wake_lock_expire_ms = expire_ms;
    }
}

static void *xrealloc(void *ptr, size_t size) {
    void *p = realloc(ptr, size);
    if (!p) {
        _exit(1);
    }
    return p;
}

static void *xcalloc(size_t count, size_t size) {
    void *p = calloc(count, size);
    if (!p) {
        _exit(1);
    }
    return p;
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
    FILE *f = fopen(WAKE_CONFIG_PATH, "r");
    if (!f) return;

    char *line = NULL;
    size_t len = 0;
    while (getline(&line, &len, f) > 0) {
        parse_config_line(line, "box_path", g_box_path, sizeof(g_box_path));
    }
    rewind(f);
    while (getline(&line, &len, f) > 0) {
        parse_config_line(line, "run_path", g_run_path, sizeof(g_run_path));
        parse_config_line(line, "state_dir", g_state_dir, sizeof(g_state_dir));
    }
    free(line);
    fclose(f);
}

static int is_coloros(void) {
#ifdef WAKE_FORCE_COLOROS
    struct stat st;
    return stat(WAKE_CGROUP_APPS, &st) == 0 && S_ISDIR(st.st_mode);
#else
    char brand[PROP_VALUE_MAX + 1] = {0};
    char oplus_rom[PROP_VALUE_MAX + 1] = {0};
    __system_property_get("ro.product.brand", brand);
    __system_property_get("ro.build.version.oplusrom", oplus_rom);

    for (char *p = brand; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }

    int oplus = strcmp(brand, "oppo") == 0 ||
                strcmp(brand, "oneplus") == 0 ||
                strcmp(brand, "realme") == 0 ||
                strcmp(brand, "oplus") == 0 ||
                oplus_rom[0] != '\0';
    if (!oplus) return 0;

    struct stat st;
    return stat(WAKE_CGROUP_APPS, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static void add_sum(long long uid, uint64_t rx) {
    if (g_sums_count == g_sums_cap) {
        g_sums_cap = g_sums_cap ? g_sums_cap * 2 : 64;
        g_sums = xrealloc(g_sums, g_sums_cap * sizeof(*g_sums));
    }
    g_sums[g_sums_count++] = (sum_entry){ .uid = uid, .sum = rx };
}

static int compare_sum_entry(const void *a, const void *b) {
    const sum_entry *sa = (const sum_entry *)a;
    const sum_entry *sb = (const sum_entry *)b;
    if (sa->uid < sb->uid) return -1;
    if (sa->uid > sb->uid) return 1;
    return 0;
}

static void aggregate_sums(void) {
    if (g_sums_count <= 1) return;
    qsort(g_sums, g_sums_count, sizeof(*g_sums), compare_sum_entry);
    size_t out = 0;
    for (size_t i = 0; i < g_sums_count; i++) {
        if (out > 0 && g_sums[out - 1].uid == g_sums[i].uid) {
            g_sums[out - 1].sum += g_sums[i].sum;
        } else {
            g_sums[out++] = g_sums[i];
        }
    }
    g_sums_count = out;
}

static size_t uid_hash(long long uid, size_t cap) {
    uint64_t x = (uint64_t)uid;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return (size_t)x & (cap - 1);
}

static uid_state *find_state(long long uid) {
    if (g_states_cap == 0) return NULL;
    size_t idx = uid_hash(uid, g_states_cap);
    for (;;) {
        uid_state *st = &g_states[idx];
        if (!st->used) return NULL;
        if (st->uid == uid) return st;
        idx = (idx + 1) & (g_states_cap - 1);
    }
}

static void grow_states(void) {
    size_t new_cap = g_states_cap ? g_states_cap * 2 : 128;
    uid_state *new_states = xcalloc(new_cap, sizeof(*new_states));
    for (size_t i = 0; i < g_states_cap; i++) {
        uid_state *old = &g_states[i];
        if (!old->used) continue;
        size_t idx = uid_hash(old->uid, new_cap);
        while (new_states[idx].used) idx = (idx + 1) & (new_cap - 1);
        new_states[idx] = *old;
    }
    free(g_states);
    g_states = new_states;
    g_states_cap = new_cap;
}

static uid_state *get_or_create_state(long long uid) {
    uid_state *st = find_state(uid);
    if (st) return st;
    if (g_states_cap == 0 || (g_states_count + 1) * 2 >= g_states_cap) {
        grow_states();
    }
    size_t idx = uid_hash(uid, g_states_cap);
    while (g_states[idx].used) idx = (idx + 1) & (g_states_cap - 1);
    st = &g_states[idx];
    memset(st, 0, sizeof(*st));
    st->uid = uid;
    st->used = 1;
    g_states_count++;
    return st;
}

static void add_candidate(long long uid, uint64_t prev, uint64_t sum) {
    if (g_cands_count == g_cands_cap) {
        g_cands_cap = g_cands_cap ? g_cands_cap * 2 : 16;
        g_cands = xrealloc(g_cands, g_cands_cap * sizeof(*g_cands));
    }
    g_cands[g_cands_count++] = (thaw_candidate){ .uid = uid, .prev = prev, .sum = sum };
}

static size_t inode_hash(uint64_t inode, size_t cap) {
    uint64_t x = inode;
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return (size_t)x & (cap - 1);
}

static sock_state *sock_table_lookup(sock_state *table, size_t cap, uint64_t inode) {
    if (!table || cap == 0) return NULL;
    size_t idx = inode_hash(inode, cap);
    for (;;) {
        sock_state *entry = &table[idx];
        if (entry->inode == 0) return NULL;
        if (entry->inode == inode) return entry;
        idx = (idx + 1) & (cap - 1);
    }
}

static int sock_table_insert(sock_state *table, size_t cap, uint64_t inode, long long uid, uint64_t rx) {
    size_t idx = inode_hash(inode, cap);
    for (;;) {
        sock_state *entry = &table[idx];
        if (entry->inode == 0) {
            entry->inode = inode;
            entry->uid = uid;
            entry->rx = rx;
            return 1;
        }
        if (entry->inode == inode) {
            entry->uid = uid;
            entry->rx = rx;
            return 0;
        }
        idx = (idx + 1) & (cap - 1);
    }
}

static void sock_curr_grow(void) {
    size_t new_cap = g_sock_curr_cap ? g_sock_curr_cap * 2 : 256;
    sock_state *new_table = xcalloc(new_cap, sizeof(*new_table));
    if (g_sock_curr && g_sock_curr_cap) {
        for (size_t i = 0; i < g_sock_curr_cap; i++) {
            sock_state *entry = &g_sock_curr[i];
            if (entry->inode == 0) continue;
            sock_table_insert(new_table, new_cap, entry->inode, entry->uid, entry->rx);
        }
    }
    free(g_sock_curr);
    g_sock_curr = new_table;
    g_sock_curr_cap = new_cap;
}

static void add_trigger_uid(long long uid) {
    for (size_t i = 0; i < g_triggers_count; i++) {
        if (g_triggers[i] == uid) return;
    }
    if (g_triggers_count == g_triggers_cap) {
        g_triggers_cap = g_triggers_cap ? g_triggers_cap * 2 : 16;
        g_triggers = xrealloc(g_triggers, g_triggers_cap * sizeof(*g_triggers));
    }
    g_triggers[g_triggers_count++] = uid;
}

static int uid_triggered(long long uid) {
    for (size_t i = 0; i < g_triggers_count; i++) {
        if (g_triggers[i] == uid) return 1;
    }
    return 0;
}

static void sock_scan_begin(void) {
    if (g_sock_curr && g_sock_curr_cap) {
        memset(g_sock_curr, 0, g_sock_curr_cap * sizeof(*g_sock_curr));
    }
    g_sock_curr_count = 0;
    g_triggers_count = 0;
}

static void sock_scan_end(void) {
    sock_state *tmp = g_sock_prev;
    size_t tmp_cap = g_sock_prev_cap;
    g_sock_prev = g_sock_curr;
    g_sock_prev_cap = g_sock_curr_cap;
    g_sock_curr = tmp;
    g_sock_curr_cap = tmp_cap;
}

static void track_socket(long long uid, uint64_t inode, uint64_t rx) {
    if (inode == 0) return;
    sock_state *old = sock_table_lookup(g_sock_prev, g_sock_prev_cap, inode);
    if (old) {
        if (rx > old->rx) add_trigger_uid(uid);
    } else if (rx > 0) {
        add_trigger_uid(uid);
    }

    if (g_sock_curr_cap == 0 || (g_sock_curr_count + 1) * 2 >= g_sock_curr_cap) {
        sock_curr_grow();
    }
    if (sock_table_insert(g_sock_curr, g_sock_curr_cap, inode, uid, rx)) {
        g_sock_curr_count++;
    }
}

static void scan_proc_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[2048];
    if (!fgets(line, sizeof(line), f)) {
        fclose(f);
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *tokens[10];
        int nt = 0;
        char *saveptr = NULL;
        for (char *p = strtok_r(line, " \t\r\n", &saveptr);
             p && nt < 10;
             p = strtok_r(NULL, " \t\r\n", &saveptr)) {
            tokens[nt++] = p;
        }
        if (nt < 10) continue;

        uint64_t rx = 0;
        char *colon = strchr(tokens[4], ':');
        if (colon) rx = strtoull(colon + 1, NULL, 16);
        long long uid = strtoll(tokens[7], NULL, 10);
        uint64_t inode = strtoull(tokens[9], NULL, 10);
        if (uid >= 10000) {
            add_sum(uid, rx);
            track_socket(uid, inode, rx);
        }
    }
    fclose(f);
}

static void collect_candidates(int warmup) {
    g_sums_count = 0;
    sock_scan_begin();
    scan_proc_file(WAKE_PROC_ROOT "/net/tcp");
    scan_proc_file(WAKE_PROC_ROOT "/net/tcp6");
    scan_proc_file(WAKE_PROC_ROOT "/net/udp");
    scan_proc_file(WAKE_PROC_ROOT "/net/udp6");
    sock_scan_end();
    aggregate_sums();

    for (size_t i = 0; i < g_states_cap; i++) {
        if (g_states[i].used) g_states[i].seen = 0;
    }
    g_cands_count = 0;

    for (size_t i = 0; i < g_sums_count; i++) {
        long long uid = g_sums[i].uid;
        uint64_t sum = g_sums[i].sum;
        uid_state *st = find_state(uid);
        if (!st) {
            st = get_or_create_state(uid);
            st->prev = sum;
            st->seen = 1;
            continue;
        }
        uint64_t prev = st->prev;
        st->prev = sum;
        st->seen = 1;
        if (warmup <= 0 && (sum > prev || uid_triggered(uid))) {
            add_candidate(uid, prev, sum);
        }
    }

    for (size_t i = 0; i < g_states_cap; i++) {
        if (g_states[i].used && !g_states[i].seen) {
            g_states[i].prev = 0;
        }
    }
}

static int read_first_char(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    char c = 0;
    ssize_t n = read(fd, &c, 1);
    close(fd);
    if (n != 1) return -1;
    return (unsigned char)c;
}

static int write_zero(const char *path) {
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    ssize_t n = write(fd, "0\n", 2);
    close(fd);
    return n == 2 ? 0 : -1;
}

static void uid_cgroup_dir(long long uid, char *out, size_t out_size) {
    snprintf(out, out_size, WAKE_CGROUP_APPS "/uid_%lld", uid);
}

static int thaw_uid(long long uid) {
    char uid_dir[PATH_MAX];
    uid_cgroup_dir(uid, uid_dir, sizeof(uid_dir));
    DIR *dir = opendir(uid_dir);
    int frozen_found = 0;
    int thawed = 0;

    if (dir) {
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            if (strncmp(entry->d_name, "pid_", 4) != 0) continue;
            char freeze_path[PATH_MAX];
            snprintf(freeze_path, sizeof(freeze_path), "%s/%s/cgroup.freeze", uid_dir, entry->d_name);
            if (read_first_char(freeze_path) == '1') {
                frozen_found = 1;
                if (write_zero(freeze_path) == 0) {
                    thawed++;
                }
            }
        }
        closedir(dir);
    }

    if (frozen_found) {
        char parent_freeze[PATH_MAX];
        snprintf(parent_freeze, sizeof(parent_freeze), "%s/cgroup.freeze", uid_dir);
        write_zero(parent_freeze);
    }
    return thawed;
}

static void log_thaw(long long uid, uint64_t prev, uint64_t sum, int thawed, int suppressed) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[64];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S %Z", &tm);

    char log_path[PATH_MAX];
    snprintf(log_path, sizeof(log_path), "%s/run.log", g_run_path);
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;

    char line[320];
    int n = snprintf(line, sizeof(line),
                     "[%s] [Info]: ColorOS thaw: uid=%lld queue=%llu->%llu thawed=%d suppressed=%d\n",
                     ts, uid, (unsigned long long)prev, (unsigned long long)sum, thawed, suppressed);
    if (n > 0) {
        ssize_t ignored = write(fd, line, (size_t)n);
        (void)ignored;
    }
    close(fd);
}

static int acquire_lock(void) {
    char lock_path[PATH_MAX];
    snprintf(lock_path, sizeof(lock_path), "%s/thaw_monitor.flock", g_state_dir);
    int fd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }

    snprintf(g_pid_path, sizeof(g_pid_path), "%s/thaw_monitor.pid", g_state_dir);
    FILE *pid_file = fopen(g_pid_path, "w");
    if (pid_file) {
        fprintf(pid_file, "%d\n", getpid());
        fclose(pid_file);
    }
    return fd;
}

int box_thaw_main(void) {
    setenv("TZ", "Asia/Shanghai", 1);
    tzset();

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    load_config();
    if (!is_coloros()) return 0;

    mkdir(g_state_dir, 0700);
    mkdir(g_run_path, 0755);
    chmod(g_state_dir, 0700);

    int lock_fd = acquire_lock();
    if (lock_fd < 0) return 0;
    (void)write_wake_lock_file(WAKE_UNLOCK_PATH);

    int warmup = 2;

    while (!g_stop) {
        collect_candidates(warmup);
        if (warmup <= 0) {
            int wake_lock_held = 0;
            for (size_t i = 0; i < g_cands_count; i++) {
                thaw_candidate *cand = &g_cands[i];
                uid_state *st = find_state(cand->uid);
                if (!st) continue;
                long long now_sec = boot_seconds();
                if (st->last_thaw != 0 && now_sec - st->last_thaw < 1) continue;
                int thawed = thaw_uid(cand->uid);
                if (thawed > 0) {
                    if (!wake_lock_held) {
                        hold_wake_lock_briefly();
                        wake_lock_held = 1;
                    }
                    st->last_thaw = now_sec;
                    if (st->last_log == 0 || now_sec - st->last_log >= LOG_INTERVAL_SECONDS) {
                        log_thaw(cand->uid, cand->prev, cand->sum, thawed, st->suppressed_logs);
                        st->last_log = now_sec;
                        st->suppressed_logs = 0;
                    } else {
                        st->suppressed_logs++;
                    }
                }
            }
        }
        if (warmup > 0) warmup--;

        maybe_release_wake_lock(0);

        long long next_ms = boot_millis() + POLL_INTERVAL_MS;
        if (g_wake_lock_active && g_wake_lock_expire_ms < next_ms) {
            next_ms = g_wake_lock_expire_ms;
        }
        sleep_until_ms(next_ms);
    }

    maybe_release_wake_lock(1);
    close(lock_fd);
    if (g_pid_path[0]) unlink(g_pid_path);
    return 0;
}
