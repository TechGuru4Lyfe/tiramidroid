// SPDX-License-Identifier: Apache-2.0
// Test program for a PC: renderer without a window. "kill -USR1" writes the screen to the given PPM file.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include "renderer.h"
int main(int c, char** v) {
    if (c < 6) return 1;
    sigset_t s;
    sigemptyset(&s); sigaddset(&s, SIGUSR1); sigaddset(&s, SIGTERM); sigaddset(&s, SIGINT);
    pthread_sigmask(SIG_BLOCK, &s, nullptr);
    if (!tira_start(v[1], atoi(v[2]), atoi(v[3]), atoi(v[4]), 60)) return 2;
    fprintf(stderr, "ready\n");
    for (int n; !sigwait(&s, &n) && n == SIGUSR1;) {
        std::vector<uint8_t> p; int w, h;
        if (!tira_snapshot(p, w, h)) { fprintf(stderr, "no picture yet\n"); continue; }
        std::string t = std::string(v[5]) + ".tmp";
        FILE* f = fopen(t.c_str(), "wb");
        fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (size_t i = 0; i < p.size(); i += 4) fwrite(&p[i], 1, 3, f);
        fclose(f);
        rename(t.c_str(), v[5]);
        fprintf(stderr, "frame %u saved\n", tira_frames());
    }
    tira_stop();
}
