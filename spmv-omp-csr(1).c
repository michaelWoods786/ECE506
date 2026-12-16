/* spmv-omp-csr.c -- OpenMP SpMV over CSR.  YOUR FILE (Task 1).
 *
 * A complete program: it reads the matrix, runs the sequential CSR baseline,
 * checks the answer, times the kernel and reports. The two kernels marked
 * YOUR CODE are sequential; parallelize them and leave the rest alone so
 * that everyone's numbers are measured the same way.
 *
 *   build:  gcc -fopenmp -O3 -o spmv-omp-csr spmv-omp-csr.c
 *   run:    ./spmv-omp-csr matrices/3elt_dual.mtx [--threads=8]
 *               [--schedule=static|dynamic[,chunk]|guided[,chunk]]
 *               [--partition=row|nnz] [--iters=N]
 *
 * --threads     defaults to OMP_NUM_THREADS (else all cores)
 * --schedule    OpenMP loop schedule, applied with omp_set_schedule(); see
 *               set_schedule() below. Default: static.
 * --partition   row: threads share the rows; nnz: threads share the
 *               nonzeros. Default: row.
 *
 * Every run prints PASS or FAIL against the sequential baseline and exits
 * nonzero on FAIL. Timings are the average over several iterations and
 * exclude the file read.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <omp.h>
#include "cmdline.h"
#include "input.h"
#include "config.h"
#include "timer.h"
#include "formats.h"
#include "alloc.h"

/* ====================================================================
 *                            YOUR CODE
 * ==================================================================== */

/* Design notes
 *
 * Both kernels give every row to exactly one thread, and each row is summed
 * in the same order as csr_spmv(), so the result is bit-identical to the
 * sequential baseline (relative L2 error 0) and no reduction/atomics on y
 * are needed. Every loop uses schedule(runtime), so the schedule set by
 * --schedule (omp_set_schedule() in main) takes effect without recompiling.
 *
 * row: the parallel loop runs over rows; a chunk is a number of ROWS.
 *
 * nnz: the nonzeros are cut into NNZ_BLOCKS_PER_THREAD * nthreads blocks of
 *      (almost) equal nonzero count; a block boundary is moved to the start
 *      of the next row (binary search in row_ptr), so rows are never split. The parallel loop runs over those blocks; a chunk is a
 *      number of BLOCKS. With the default static schedule every thread gets
 *      NNZ_BLOCKS_PER_THREAD contiguous blocks, i.e. ~nnz/nthreads nonzeros,
 *      the classic nonzero-balanced split. dynamic/guided can additionally
 *      rebalance blocks at run time (e.g. --schedule=dynamic,1).
 *      A single row longer than nnz/nblocks lands in one block (the blocks
 *      next to it come out empty); that is the granularity limit of keeping
 *      rows whole.
 */

#define NNZ_BLOCKS_PER_THREAD 16

static inline int row_at_nnz(const int * row_ptr, int m, long long target)
{
    int lo = 0, hi = m;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (row_ptr[mid] < target) lo = mid + 1;
        else                       hi = mid;
    }
    return lo;
}

/* First row of nnz block b; block b covers rows [start(b), start(b+1)).
 * start(0) == 0 and start(nblocks) == num_rows, so the blocks tile every
 * row exactly once (trailing empty rows included). */
static inline int nnz_block_start(const csr_matrix * A, int b, int nblocks)
{
    if (b >= nblocks) return A->num_rows;
    long long target = (long long)A->num_nonzeros * b / nblocks;
    return row_at_nnz(A->row_ptr, A->num_rows, target);
}

static inline int nnz_block_count(int num_rows)
{
    int nblocks = omp_get_max_threads() * NNZ_BLOCKS_PER_THREAD;
    if (nblocks > num_rows) nblocks = num_rows;
    if (nblocks < 1)        nblocks = 1;
    return nblocks;
}

/* ---- load-imbalance measurement (Task 2c) --------------------------------
 *
 * The FIRST call of either kernel (the correctness call in main, not timed)
 * runs an instrumented copy of the kernel IMB_REPS times with the same
 * schedule and partitioning, and records for every thread
 *     work = inner-loop iterations it executed (nonzeros for CSR and ELL-nnz,
 *            nonzeros + padding slots for ELL-row)
 *     time = seconds it spent inside the parallel loop (nowait, so a thread
 *            that finishes early stops its clock instead of waiting)
 * and prints them, plus max/avg for both. max/avg = 1 is perfect balance;
 * the loop takes as long as the busiest thread, so max/avg - 1 is roughly
 * the fraction of the run the other threads spend idle.
 * The instrumented copy also computes y, so the PASS check covers it too.
 * Every later call (warmup + timed loop) runs the uninstrumented kernel.
 */
#define IMB_REPS 20
static int imb_done = 0;

static void imb_report(const long long * work, const double * tsec, int nt)
{
    long long wmax = 0, wsum = 0;
    double tmax = 0.0, tsum = 0.0;
    for (int t = 0; t < nt; t++) {
        wsum += work[t]; if (work[t] > wmax) wmax = work[t];
        tsum += tsec[t]; if (tsec[t] > tmax) tmax = tsec[t];
    }
    double wavg = (double)wsum / nt, tavg = tsum / nt;

    printf("per-thread work:");
    for (int t = 0; t < nt; t++) printf(" %lld", work[t] / IMB_REPS);
    printf("\nper-thread time_us:");
    for (int t = 0; t < nt; t++) printf(" %.1f", 1e6 * tsec[t] / IMB_REPS);
    printf("\nimbalance (work max/avg) max=%.0f avg=%.0f %.4f\n",
           wmax / (double)IMB_REPS, wavg / IMB_REPS, wavg > 0 ? wmax / wavg : 0.0);
    printf("imbalance (time max/avg) max=%.1fus avg=%.1fus %.4f\n",
           1e6 * tmax / IMB_REPS, 1e6 * tavg / IMB_REPS, tavg > 0 ? tmax / tavg : 0.0);
    fflush(stdout);
}
/* Instrumented copies of the two kernels below: same loops, same
 * schedule(runtime), plus per-thread counters. Used once, never timed. */
static void csr_rows_measured(const csr_matrix * A, const float * x, float * y,
                              long long * work, double * tsec, int * nt)
{
    const int * row_ptr = A->row_ptr; const int * col_idx = A->col_idx;
    const float * vals = A->vals; const int m = A->num_rows;
    #pragma omp parallel
    {
        const int tid = omp_get_thread_num();
        #pragma omp single
        *nt = omp_get_num_threads();
        long long w = 0;
        const double t0 = omp_get_wtime();
        #pragma omp for schedule(runtime) nowait
        for (int i = 0; i < m; i++) {
            float sum = 0.0f;
            for (int k = row_ptr[i]; k < row_ptr[i+1]; k++)
                sum += vals[k] * x[col_idx[k]];
            y[i] = sum;
            w += row_ptr[i+1] - row_ptr[i];
        }
        tsec[tid] += omp_get_wtime() - t0;
        work[tid] += w;
    }
}

static void csr_nnz_measured(const csr_matrix * A, const float * x, float * y,
                             long long * work, double * tsec, int * nt)
{
    const int * row_ptr = A->row_ptr; const int * col_idx = A->col_idx;
    const float * vals = A->vals; const int nblocks = nnz_block_count(A->num_rows);
    #pragma omp parallel
    {
        const int tid = omp_get_thread_num();
        #pragma omp single
        *nt = omp_get_num_threads();
        long long w = 0;
        const double t0 = omp_get_wtime();
        #pragma omp for schedule(runtime) nowait
        for (int b = 0; b < nblocks; b++) {
            const int r0 = nnz_block_start(A, b, nblocks), r1 = nnz_block_start(A, b + 1, nblocks);
            for (int i = r0; i < r1; i++) {
                float sum = 0.0f;
                for (int k = row_ptr[i]; k < row_ptr[i+1]; k++)
                    sum += vals[k] * x[col_idx[k]];
                y[i] = sum;
            }
            w += row_ptr[r1] - row_ptr[r0];
        }
        tsec[tid] += omp_get_wtime() - t0;
        work[tid] += w;
    }
}

typedef void (*csr_measured_fn)(const csr_matrix *, const float *, float *,
                                long long *, double *, int *);

static void measure_imbalance(csr_measured_fn fn, const csr_matrix * A,
                              const float * x, float * y)
{
    int maxt = omp_get_max_threads(), nt = 0;
    long long * work = (long long*)calloc(maxt, sizeof(long long));
    double    * tsec = (double*)   calloc(maxt, sizeof(double));
    for (int r = 0; r < IMB_REPS; r++)
        fn(A, x, y, work, tsec, &nt);
    imb_report(work, tsec, nt);
    free(work); free(tsec);
}

static void spmv_csr_rows(const csr_matrix * A, const float * x, float * y)
{
    if (!imb_done) { imb_done = 1; measure_imbalance(csr_rows_measured, A, x, y); return; }
    const int   * row_ptr = A->row_ptr;
    const int   * col_idx = A->col_idx;
    const float * vals    = A->vals;
    const int m = A->num_rows;

    #pragma omp parallel for schedule(runtime)
    for (int i = 0; i < m; i++) {
        float sum = 0.0f;
        for (int k = row_ptr[i]; k < row_ptr[i+1]; k++)
            sum += vals[k] * x[col_idx[k]];
        y[i] = sum;
    }
}

/* Nonzero-based partitioning (Task 1b): every block, and hence (under the
 * static schedule) every thread, gets about the same number of nonzeros. */
static void spmv_csr_nnz(const csr_matrix * A, const float * x, float * y)
{
    if (!imb_done) { imb_done = 1; measure_imbalance(csr_nnz_measured, A, x, y); return; }
    const int   * row_ptr = A->row_ptr;
    const int   * col_idx = A->col_idx;
    const float * vals    = A->vals;
    const int nblocks = nnz_block_count(A->num_rows);

    #pragma omp parallel for schedule(runtime)
    for (int b = 0; b < nblocks; b++) {
        const int r0 = nnz_block_start(A, b,     nblocks);
        const int r1 = nnz_block_start(A, b + 1, nblocks);
        for (int i = r0; i < r1; i++) {
            float sum = 0.0f;
            for (int k = row_ptr[i]; k < row_ptr[i+1]; k++)
                sum += vals[k] * x[col_idx[k]];
            y[i] = sum;
        }
    }
}

/* ====================================================================
 *                      provided -- no need to edit
 * ==================================================================== */

static void usage(char** argv)
{
    printf("Usage: %s my_matrix.mtx [--threads=N] [--schedule=S[,chunk]] "
           "[--partition=row|nnz] [--iters=N]\n", argv[0]);
    printf("  --schedule=S    static (default), dynamic, guided; optional ,chunk\n");
    printf("  --partition=P   row (default) or nnz\n");
    printf("  --iters=N       fix the timed iteration count instead of picking it\n");
}

/* --schedule=static | dynamic,64 | guided  ->  omp_set_schedule().
 * Returns 0 on success. */
static int set_schedule(const char * spec)
{
    char kind[32]; int chunk = 0;
    if (sscanf(spec, "%31[a-z],%d", kind, &chunk) < 1) return -1;
    if      (strcmp(kind, "static")  == 0) omp_set_schedule(omp_sched_static,  chunk);
    else if (strcmp(kind, "dynamic") == 0) omp_set_schedule(omp_sched_dynamic, chunk);
    else if (strcmp(kind, "guided")  == 0) omp_set_schedule(omp_sched_guided,  chunk);
    else if (strcmp(kind, "auto")    == 0) omp_set_schedule(omp_sched_auto,    chunk);
    else return -1;
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 1 || get_arg(argc, argv, "help") != NULL) {
        usage(argv);
        return argc == 1 ? -1 : 0;
    }
    const char * mm_filename = argv[1];

    int fixed_iters = get_argval_int(argc, argv, "iters", 0);
    int threads     = get_argval_int(argc, argv, "threads", 0);
    if (threads > 0) omp_set_num_threads(threads);

    const char * schedule = get_argval(argc, argv, "schedule");
    if (!schedule) schedule = "static";
    if (set_schedule(schedule) != 0) {
        fprintf(stderr, "bad --schedule=%s\n", schedule); return -1;
    }

    const char * partition = get_argval(argc, argv, "partition");
    if (!partition) partition = "row";
    void (*kernel)(const csr_matrix *, const float *, float *);
    if      (strcmp(partition, "row") == 0) kernel = spmv_csr_rows;
    else if (strcmp(partition, "nnz") == 0) kernel = spmv_csr_nnz;
    else { fprintf(stderr, "bad --partition=%s (row or nnz)\n", partition); return -1; }

    /* ---- load (not timed) ---- */
    coo_matrix coo;
    read_coo_matrix(&coo, mm_filename);

    float * x     = (float*)alloc_array(coo.num_cols, sizeof(float));
    float * y     = (float*)alloc_array(coo.num_rows, sizeof(float));
    float * y_ref = (float*)alloc_array(coo.num_rows, sizeof(float));
    fill_problem(&coo, x, 13);

    csr_matrix csr;
    coo_to_csr(&coo, &csr);
    delete_coo_matrix(&coo);

    int nthreads = 0;
    #pragma omp parallel
    {
        #pragma omp master
        nthreads = omp_get_num_threads();
    }
    printf("\nfile=%s rows=%d cols=%d nonzeros=%d\n",
           mm_filename, csr.num_rows, csr.num_cols, csr.num_nonzeros);
    printf("threads=%d schedule=%s partition=%s\n", nthreads, schedule, partition);
    printf("storage: CSR %.2f MB\n", storage_bytes_csr(&csr) / 1e6);
    fflush(stdout);

    /* ---- correctness: your kernel against the sequential baseline ---- */
    csr_spmv(&csr, x, y_ref);
    kernel(&csr, x, y);

    double num = 0.0, den = 0.0;
    for (int i = 0; i < csr.num_rows; i++) {
        double d = (double)y[i] - (double)y_ref[i];
        num += d * d;
        den += (double)y_ref[i] * (double)y_ref[i];
    }
    double rel_err = (den > 0.0) ? sqrt(num / den) : sqrt(num);
    int ok = rel_err < 1e-5;
    printf("correctness vs sequential CSR: %s (relative L2 error %.3e)\n",
           ok ? "PASS" : "FAIL", rel_err);
    if (!ok) return 1;

    /* ---- timing ---- */
    double t0 = wall_seconds();
    kernel(&csr, x, y);                                   // warmup
    double est = wall_seconds() - t0;

    int num_iterations = fixed_iters > 0 ? fixed_iters : pick_iterations(est);
    printf("\tPerforming %d iterations\n", num_iterations);

    t0 = wall_seconds();
    for (int j = 0; j < num_iterations; j++)
        kernel(&csr, x, y);
    double sec_per_iteration = (wall_seconds() - t0) / (double)num_iterations;

    double GFLOPs = (sec_per_iteration == 0) ? 0 :
                    (2.0 * (double)csr.num_nonzeros / sec_per_iteration) / 1e9;
    double GBYTEs = (sec_per_iteration == 0) ? 0 :
                    ((double)bytes_per_csr_spmv(&csr) / sec_per_iteration) / 1e9;
    printf("\tbenchmarking OpenMP CSR-SpMV: %8.4f ms ( %5.2f GFLOP/s %5.1f GB/s)\n",
           sec_per_iteration * 1000.0, GFLOPs, GBYTEs);

    delete_csr_matrix(&csr);
    free(x); free(y); free(y_ref);
    return 0;
}
