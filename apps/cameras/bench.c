// SPDX-License-Identifier: AGPL-3.0-or-later
/* bench: how fast one camera can be on this phone, run by hand over SSH
 * (make bench, then copy build/arm/cameras-bench to the phone):
 *     cameras-bench URL [COUNT] [WIDTH HEIGHT]
 * fetches the picture COUNT times (default 20) the way the app does and
 * decodes each into a WIDTH x HEIGHT box (default 800 x 480, the whole
 * screen), printing how long each part took. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "fetch.h"
#include "picture.h"

static double ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s URL [COUNT] [WIDTH HEIGHT]\n", argv[0]);
        return 2;
    }
    int n = argc > 2 ? atoi(argv[2]) : 20, bw = argc > 4 ? atoi(argv[3]) : 800, bh = argc > 4 ? atoi(argv[4]) : 480;
    fetcher *f = fetch_new(argv[1]);
    picture *p = picture_new();
    uint32_t *box = malloc((size_t)bw * bh * 4);
    if (!f || !p || !box) return 1;
    double tf = 0, td = 0, start = ms();
    int good = 0;
    for (int i = 0; i < n; i++) {
        char err[64];
        unsigned char *jpg;
        size_t len;
        int w, h, sc;
        double t0 = ms();
        if (fetch_get(f, &jpg, &len, err, sizeof err) < 0) {
            printf("%2d: fetch failed: %s\n", i + 1, err);
            continue;
        }
        double t1 = ms();
        if (picture_make(p, jpg, len, box, bw, bh, 0, &w, &h, &sc, err, sizeof err) < 0) {
            printf("%2d: decode failed: %s\n", i + 1, err);
            continue;
        }
        double t2 = ms();
        printf("%2d: %zu bytes, %d x %d read at 1/%d: fetch %.0f ms, decode %.0f ms\n", i + 1, len, w, h, 1 << sc, t1 - t0, t2 - t1);
        tf += t1 - t0;
        td += t2 - t1;
        good++;
    }
    if (good)
        printf("%d of %d: fetch %.0f ms, decode %.0f ms on average; %.1f pictures a second one after another\n",
               good, n, tf / good, td / good, good * 1000.0 / (ms() - start));
    return good ? 0 : 1;
}
