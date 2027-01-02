#include <stdio.h>
#include <string.h>
#include "net_sync.h"

int box_events_main(void);
int box_addr_main(void);
int box_thaw_main(void);
int box_guard_main(void);

static void usage(const char *prog) {
    fprintf(stderr, "Usage: %s {events|addr|thaw|guard|net-sync}\n", prog);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    if (strcmp(argv[1], "events") == 0) {
        return box_events_main();
    }
    if (strcmp(argv[1], "addr") == 0) {
        return box_addr_main();
    }
    if (strcmp(argv[1], "thaw") == 0) {
        return box_thaw_main();
    }
    if (strcmp(argv[1], "guard") == 0) {
        return box_guard_main();
    }
    if (strcmp(argv[1], "net-sync") == 0) {
        return box_net_sync_main(argc, argv);
    }

    fprintf(stderr, "Unknown mode: %s\n", argv[1]);
    usage(argv[0]);
    return 2;
}
