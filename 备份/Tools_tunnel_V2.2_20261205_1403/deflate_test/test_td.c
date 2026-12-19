/* Host-side test driver for tun_deflate.c (not part of firmware).
 * usage: test_td <infile> <outfile> [chunk] [skip]
 *   chunk: 0 = pseudo-random chunk sizes 1..2048, otherwise fixed chunk size
 *   skip : number of leading input bytes to ignore (to vary the start offset)
 * Writes the concatenated raw-deflate stream to <outfile>, prints stats.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "tun_deflate.h"

static td_t g_td;
static uint8_t g_in[16u * 1024u * 1024u];
static uint8_t g_out[40u * 1024u * 1024u];
static uint8_t g_chunk[TD_OUT_MAX];

static void check_tables(void)
{
    int c, d;

    /* td_len2sym is static inside tun_deflate.c; its correctness is covered by the round trips.
     * Here we check the distance-code table, which lives in the state struct. */
    td_init(&g_td);
    for (d = 1; d <= 32768; d++) {
        int v = d - 1;
        int c2 = g_td.d2c[(v < 256) ? v : (256 + (v >> 7))];
        int dbase[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
        int dextra[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
        if (!(d >= dbase[c2] && d < dbase[c2] + (1 << dextra[c2]))) {
            fprintf(stderr, "BAD d2c d=%d c=%d\n", d, c2);
            exit(2);
        }
    }
}

int main(int argc, char **argv)
{
    FILE *f;
    size_t n, pos, outp = 0, loops = 1, lp;
    unsigned chunk = 0, skip = 0;
    uint32_t seed = 12345u;
    clock_t t0;
    uint32_t adler = 1;
    size_t frames = 0;

    if (argc < 3) {
        fprintf(stderr, "usage\n");
        return 1;
    }
    if (argc > 3) chunk = (unsigned)atoi(argv[3]);
    if (argc > 4) skip = (unsigned)atoi(argv[4]);
    if (argc > 5) loops = (size_t)atoi(argv[5]);
    f = fopen(argv[1], "rb");
    if (!f) return 1;
    n = fread(g_in, 1, sizeof(g_in), f);
    fclose(f);
    if (skip >= n) skip = 0;

    check_tables();
    td_init(&g_td);
    t0 = clock();
    for (lp = 0; lp < loops; lp++) {
        pos = skip;
        while (pos < n) {
            size_t c = n - pos;
            size_t k;
            if (chunk == 0) {
                seed = seed * 1103515245u + 12345u;
                c = (seed >> 16) % 2048u + 1u;
            } else {
                c = chunk;
            }
            if (c > n - pos) c = n - pos;
            for (k = 0; k < 1000u; k++) { /* burn a little so the optimizer cannot cheat */ }
            k = td_compress(&g_td, &g_in[pos], (uint32_t)c, g_chunk);
            if (lp == 0) {
                if (k > TD_OUT_MAX) { fprintf(stderr, "OVERFLOW %u\n", (unsigned)k); return 3; }
                memcpy(&g_out[outp], g_chunk, k);
                outp += k;
            }
            frames++;
            pos += c;
        }
    }
    t0 = clock() - t0;
    for (pos = 0; pos < n; pos++) {
        adler = td_adler32(adler, &g_in[pos], 1);
    }
    f = fopen(argv[2], "wb");
    fwrite(g_out, 1, outp, f);
    fclose(f);
    {   /* sidecar: one "raw comp" line per frame, for per-frame verification in Python */
        char name[1024];
        FILE *g;
        size_t p2 = skip, op = 0;
        uint32_t seed2 = 12345u;
        snprintf(name, sizeof(name), "%s.txt", argv[2]);
        g = fopen(name, "w");
        td_init(&g_td);        /* same starting state as the first pass -> must reproduce it exactly */
        while (p2 < n) {
            size_t c = n - p2, k;
            if (chunk == 0) {
                seed2 = seed2 * 1103515245u + 12345u;
                c = (seed2 >> 16) % 2048u + 1u;
            } else {
                c = chunk;
            }
            if (c > n - p2) c = n - p2;
            k = td_compress(&g_td, &g_in[p2], (uint32_t)c, g_chunk);
            fprintf(g, "%lu %lu\n", (unsigned long)c, (unsigned long)k);
            p2 += c;
            op += k;
        }
        fclose(g);
        if (op != outp) { fprintf(stderr, "NONDETERMINISTIC %lu vs %lu\n", (unsigned long)op, (unsigned long)outp); return 4; }
    }
    printf("in=%lu out=%lu frames=%lu ratio=%.3f adler=%08lx secs=%.3f MB/s=%.2f\n",
           (unsigned long)n, (unsigned long)outp, (unsigned long)frames,
           (double)outp / (double)n, (unsigned long)adler,
           (double)t0 / CLOCKS_PER_SEC,
           ((double)n * loops) / ((double)t0 / CLOCKS_PER_SEC) / 1048576.0);
    return 0;
}
