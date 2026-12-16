/*
 * block_profile.c - per-block sharing profile of a cache trace.
 *
 * Groups every access by block (address >> log2(block size)) and reports:
 *   - what share of blocks fall in each sharing category
 *   - how many times each block is written, and by how many processors
 *   - "write handoffs": a write by a different processor than the block's
 *     last writer (each one forces the block to move between caches)
 *
 * Build:   gcc -O2 -o block_profile block_profile.c
 * Usage:   ./block_profile <trace> [block_bytes] [max_lines] [csv_out]
 *            block_bytes  power of 2, default 64
 *            max_lines    stop after N lines, 0 = whole trace (default)
 *            csv_out      optional: write one row per block to this file
 * Examples:
 *   ./block_profile traces/streamcluster_simlarge_cleaned
 *   ./block_profile traces/streamcluster_simlarge_cleaned 128
 *   ./block_profile traces/swaptions_medium_cleaned 64 50000000
 *   ./block_profile traces/streamcluster_simlarge_cleaned 64 0 profile.csv
 *
 * Trace lines look like:   <proc#> <r|w> <hex addr>
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

typedef struct {
    uint64_t block;      /* block number; slot is empty when used == 0 */
    uint64_t reads, writes, handoffs;
    uint32_t rmask, wmask;
    int32_t  last_writer;
    uint8_t  used;
} Entry;

static Entry   *table = NULL;
static uint64_t cap = 0, count = 0;

static uint64_t hash64(uint64_t x) {
    x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

static void insert_raw(Entry *t, uint64_t c, const Entry *e) {
    uint64_t i = hash64(e->block) & (c - 1);
    while (t[i].used) i = (i + 1) & (c - 1);
    t[i] = *e;
}

static void grow(void) {
    uint64_t ncap = cap ? cap * 2 : (1u << 20);
    Entry *nt = calloc(ncap, sizeof(Entry));
    if (!nt) { fprintf(stderr, "out of memory\n"); exit(1); }
    for (uint64_t i = 0; i < cap; i++)
        if (table[i].used) insert_raw(nt, ncap, &table[i]);
    free(table);
    table = nt;
    cap = ncap;
}

static Entry *lookup(uint64_t block) {
    if ((count + 1) * 10 > cap * 7) grow();          /* keep load under 70% */
    uint64_t i = hash64(block) & (cap - 1);
    while (table[i].used) {
        if (table[i].block == block) return &table[i];
        i = (i + 1) & (cap - 1);
    }
    table[i].used = 1;
    table[i].block = block;
    table[i].last_writer = -1;
    count++;
    return &table[i];
}

static int popcount32(uint32_t x) { return __builtin_popcount(x); }

static double pct(double x, double tot) { return tot > 0 ? 100.0 * x / tot : 0.0; }

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <trace> [block_bytes] [max_lines] [csv_out]\n", argv[0]);
        return 1;
    }
    const char *trace = argv[1];
    long block_bytes = argc > 2 ? atol(argv[2]) : 64;
    unsigned long long max_lines = argc > 3 ? strtoull(argv[3], NULL, 10) : 0;
    const char *csv_out = argc > 4 ? argv[4] : NULL;

    if (block_bytes <= 0 || (block_bytes & (block_bytes - 1))) {
        fprintf(stderr, "block_bytes must be a power of 2\n");
        return 1;
    }
    int shift = __builtin_ctzl((unsigned long)block_bytes);

    FILE *f = fopen(trace, "r");
    if (!f) { perror(trace); return 1; }

    grow();
    char line[256];
    unsigned long long n = 0;
    time_t t0 = time(NULL);

    while (fgets(line, sizeof line, f)) {
        char *p = line, *end;
        long proc = strtol(p, &end, 10);
        if (end == p) continue;
        p = end;
        while (*p == ' ' || *p == '\t') p++;
        char op = *p;
        if (op != 'r' && op != 'w') continue;
        p++;
        uint64_t addr = strtoull(p, &end, 16);
        if (end == p) continue;
        if (proc < 0 || proc > 31) continue;            /* masks hold up to 32 processors */

        Entry *e = lookup(addr >> shift);
        if (op == 'w') {
            e->writes++;
            e->wmask |= 1u << proc;
            if (e->last_writer != -1 && e->last_writer != proc) e->handoffs++;
            e->last_writer = (int32_t)proc;
        } else {
            e->reads++;
            e->rmask |= 1u << proc;
        }
        n++;
        if (n % 50000000ULL == 0)
            fprintf(stderr, "  ... %llu lines, %llu blocks, %lds\n",
                    n, (unsigned long long)count, (long)(time(NULL) - t0));
        if (max_lines && n >= max_lines) break;
    }
    fclose(f);

    /* categories: 0 private RO, 1 private written, 2 shared RO, 3 one writer, 4 several writers */
    const char *cat_names[5] = {
        "private, read-only",
        "private, written",
        "shared, read-only",
        "shared, one writer (producer-consumer)",
        "shared, several writers (migratory / false sharing)"
    };
    uint64_t cat_blocks[5] = {0}, cat_acc[5] = {0}, cat_wr[5] = {0};
    uint64_t wh[5] = {0};                       /* writes: 0, 1, 2-9, 10-99, 100+ */
    uint64_t writers_hist[33] = {0};
    uint64_t handoff_blocks = 0, total_handoffs = 0, total_writes = 0;

    Entry *top[10] = {0};                       /* top 10 by handoffs */

    for (uint64_t i = 0; i < cap; i++) {
        Entry *e = &table[i];
        if (!e->used) continue;
        int procs = popcount32(e->rmask | e->wmask);
        int nw = popcount32(e->wmask);
        int cat;
        if (procs == 1)          cat = e->writes ? 1 : 0;
        else if (e->writes == 0) cat = 2;
        else if (nw == 1)        cat = 3;
        else                     cat = 4;
        cat_blocks[cat]++;
        cat_acc[cat] += e->reads + e->writes;
        cat_wr[cat]  += e->writes;
        total_writes += e->writes;

        int k = e->writes == 0 ? 0 : e->writes == 1 ? 1 : e->writes < 10 ? 2 : e->writes < 100 ? 3 : 4;
        wh[k]++;
        if (e->writes) writers_hist[nw]++;
        if (e->handoffs) { handoff_blocks++; total_handoffs += e->handoffs; }

        if (e->handoffs) {                      /* insertion into top-10 list */
            for (int j = 0; j < 10; j++) {
                if (!top[j] || e->handoffs > top[j]->handoffs) {
                    for (int m = 9; m > j; m--) top[m] = top[m - 1];
                    top[j] = e;
                    break;
                }
            }
        }
    }

    printf("\nTrace: %s\n", trace);
    printf("Lines read: %llu   Block size: %ld B   Distinct blocks: %llu (~%.1f MB touched)\n",
           n, block_bytes, (unsigned long long)count, (double)count * block_bytes / (1 << 20));

    printf("\nSharing categories\n");
    printf("%-55s %10s %9s %11s %9s\n", "Category", "blocks", "% blocks", "% accesses", "% writes");
    for (int c = 0; c < 5; c++)
        printf("%-55s %10llu %8.1f%% %10.1f%% %8.1f%%\n", cat_names[c],
               (unsigned long long)cat_blocks[c], pct(cat_blocks[c], count),
               pct(cat_acc[c], n), pct(cat_wr[c], total_writes));

    const char *wh_names[5] = {"0", "1", "2-9", "10-99", "100+"};
    printf("\nHow many times each block is written\n");
    for (int k = 0; k < 5; k++)
        printf("  written %6s times: %10llu blocks (%5.1f%%)\n",
               wh_names[k], (unsigned long long)wh[k], pct(wh[k], count));

    printf("\nHow many different processors write each written block\n");
    for (int k = 1; k <= 32; k++)
        if (writers_hist[k])
            printf("  %2d writer(s): %10llu blocks\n", k, (unsigned long long)writers_hist[k]);

    printf("\nWrite handoffs (write by a different processor than the last writer):\n");
    printf("  blocks with at least one handoff: %llu (%.1f%% of blocks)\n",
           (unsigned long long)handoff_blocks, pct(handoff_blocks, count));
    printf("  total handoffs: %llu\n", (unsigned long long)total_handoffs);

    if (top[0]) {
        printf("\nTop 10 blocks by handoffs\n");
        printf("  %14s %10s %10s %6s %8s %9s\n", "block addr", "reads", "writes", "procs", "writers", "handoffs");
        for (int j = 0; j < 10 && top[j]; j++) {
            Entry *e = top[j];
            printf("  %#14llx %10llu %10llu %6d %8d %9llu\n",
                   (unsigned long long)(e->block << shift),
                   (unsigned long long)e->reads, (unsigned long long)e->writes,
                   popcount32(e->rmask | e->wmask), popcount32(e->wmask),
                   (unsigned long long)e->handoffs);
        }
    }

    if (csv_out) {
        FILE *o = fopen(csv_out, "w");
        if (!o) { perror(csv_out); return 1; }
        fprintf(o, "block_addr,reads,writes,procs,writers,handoffs\n");
        for (uint64_t i = 0; i < cap; i++) {
            Entry *e = &table[i];
            if (!e->used) continue;
            fprintf(o, "%#llx,%llu,%llu,%d,%d,%llu\n",
                    (unsigned long long)(e->block << shift),
                    (unsigned long long)e->reads, (unsigned long long)e->writes,
                    popcount32(e->rmask | e->wmask), popcount32(e->wmask),
                    (unsigned long long)e->handoffs);
        }
        fclose(o);
        printf("\nPer-block rows written to %s\n", csv_out);
    }

    free(table);
    return 0;
}
