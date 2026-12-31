#include <stdio.h>
#include <string.h>

int box_events_main(void);
int box_addr_main(void);
int box_thaw_main(void);

static void usage(const char *prog) {
    fprintf(stderr, "Usage: %s {events|addr|thaw}\n", prog);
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

    fprintf(stderr, "Unknown mode: %s\n", argv[1]);
    usage(argv[0]);
    return 2;
}
