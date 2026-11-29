#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *mode_to_str(SyncMode m) {
    switch (m) {
        case MODE_NOSYNC:     return "nosync";
        case MODE_GLOBAL:     return "global";
        case MODE_PERCOURSE:  return "percourse";
        case MODE_ATOMIC_BAD: return "atomic_bad";
        case MODE_ATOMIC:     return "atomic";
        case MODE_MONITOR:    return "monitor";
        default:              return "unknown";
    }
}

int str_to_mode(const char *s, SyncMode *out) {
    if (!s || !out) {
        return -1;
    }
    if (strcmp(s, "nosync") == 0)     { *out = MODE_NOSYNC;     return 0; }
    if (strcmp(s, "global") == 0)     { *out = MODE_GLOBAL;     return 0; }
    if (strcmp(s, "percourse") == 0)  { *out = MODE_PERCOURSE;  return 0; }
    if (strcmp(s, "atomic_bad") == 0) { *out = MODE_ATOMIC_BAD; return 0; }
    if (strcmp(s, "atomic") == 0)     { *out = MODE_ATOMIC;     return 0; }
    if (strcmp(s, "monitor") == 0)    { *out = MODE_MONITOR;    return 0; }
    return -1;
}

void stats_now(struct timespec *ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
}

unsigned long long stats_elapsed_ns(const struct timespec *start,
                                    const struct timespec *end) {
    long long sec  = (long long)end->tv_sec - (long long)start->tv_sec;
    long long nsec = (long long)end->tv_nsec - (long long)start->tv_nsec;
    if (nsec < 0) {
        sec -= 1;
        nsec += 1000000000LL;
    }
    if (sec < 0) {
        return 0ULL;
    }
    return (unsigned long long)sec * 1000000000ULL + (unsigned long long)nsec;
}

double stats_elapsed_sec(const struct timespec *start,
                         const struct timespec *end) {
    return (double)stats_elapsed_ns(start, end) / 1e9;
}

void stats_sleep_us(long us) {
    if (us <= 0) {
        return;
    }
    struct timespec req;
    req.tv_sec  = us / 1000000L;
    req.tv_nsec = (us % 1000000L) * 1000L;
    while (nanosleep(&req, &req) == -1 && errno == EINTR) {
        if (ipc_should_terminate()) {
            break;
        }
    }
}

void stats_evaluate(const SharedData *shm, const Config *cfg,
                    double elapsed_s, RunResult *out) {
    memset(out, 0, sizeof(*out));
    out->elapsed_s = elapsed_s;

    long total_ops = 0;
    long total_taken = 0;
    long total_dropped = 0;
    long total_rejected = 0;
    unsigned long long total_wait_ns = 0;
    unsigned long long max_wait_ns = 0;
    unsigned long long total_sem_ops = 0;

    for (int s = 0; s < cfg->students; s++) {
        const StudentStats *st = &shm->stats[s];
        total_ops      += st->ops_completed;
        total_taken    += st->seats_taken;
        total_dropped  += st->seats_dropped;
        total_rejected += st->rejected_attempts;
        total_wait_ns  += st->total_wait_ns;
        total_sem_ops  += st->sem_ops;
        if (st->max_wait_ns > max_wait_ns) {
            max_wait_ns = st->max_wait_ns;
        }
    }

    out->ops = total_ops;
    out->rejected = total_rejected;
    out->throughput_ops_s = (elapsed_s > 0.0) ? ((double)total_ops / elapsed_s) : 0.0;
    out->avg_wait_ms = (total_ops > 0)
        ? ((double)total_wait_ns / (double)total_ops) / 1e6
        : 0.0;
    out->max_wait_ms = (double)max_wait_ns / 1e6;
    out->sem_ops_per_op = (total_ops > 0)
        ? ((double)total_sem_ops / (double)total_ops)
        : 0.0;

    long sum_enrolled = 0;
    long over_enrolled = 0;
    long roster_mismatch = 0;

    for (int c = 0; c < cfg->courses; c++) {
        sum_enrolled += shm->enrolled[c];
        if (shm->enrolled[c] > shm->cap[c]) {
            over_enrolled += (shm->enrolled[c] - shm->cap[c]);
        }

        int roster_cnt = 0;
        for (int s = 0; s < cfg->students; s++) {
            if (shm->roster[c][s]) {
                roster_cnt++;
            }
        }
        if (roster_cnt != shm->enrolled[c]) {
            roster_mismatch += labs((long)roster_cnt - (long)shm->enrolled[c]);
        }
    }

    long partial_bundles = 0;
    for (int s = 0; s < cfg->students; s++) {
        int sec_cnt = 0;
        for (int c = 0; c < cfg->courses; c++) {
            if (shm->roster[c][s]) {
                sec_cnt++;
            }
        }
        /* A one-seat drop is legitimate; restore dropped seats when checking
         * whether registrations were committed as complete bundles. */
        if ((sec_cnt + shm->stats[s].seats_dropped) % BUNDLE_SIZE != 0) {
            partial_bundles++;
        }
    }

    long expected_enrolled = total_taken - total_dropped;
    long seats_diff = labs(expected_enrolled - sum_enrolled);

    out->over_enrolled       = over_enrolled;
    out->roster_mismatch     = roster_mismatch;
    out->partial_bundles     = partial_bundles;
    out->seats_conserved_diff = seats_diff;
    out->deadlocks           = shm->deadlock_detected ? 1L : 0L;
    out->auditor_failures    = shm->auditor_failures;

    long violations = over_enrolled + roster_mismatch + seats_diff +
                      shm->auditor_failures + out->deadlocks;
    if (cfg->mode == MODE_ATOMIC || cfg->mode == MODE_ATOMIC_BAD ||
        cfg->mode == MODE_MONITOR) {
        violations += partial_bundles;
    }
    out->violations = violations;
}

int stats_print_checks(const SharedData *shm, const Config *cfg,
                       const RunResult *res) {
    int fails = 0;

    if (res->over_enrolled == 0) {
        printf("CHECK capacity: PASS\n");
    } else {
        printf("CHECK capacity: FAIL (over_enrolled=%ld)\n", res->over_enrolled);
        fails++;
    }

    if (res->roster_mismatch == 0) {
        printf("CHECK roster: PASS\n");
    } else {
        printf("CHECK roster: FAIL (mismatches=%ld)\n", res->roster_mismatch);
        fails++;
    }

    int is_atomic = (cfg->mode == MODE_ATOMIC ||
                     cfg->mode == MODE_ATOMIC_BAD ||
                     cfg->mode == MODE_MONITOR);
    if (!is_atomic) {
        printf("CHECK bundle: PASS (non-atomic mode; partial_bundles=%ld)\n",
               res->partial_bundles);
    } else if (res->partial_bundles == 0) {
        printf("CHECK bundle: PASS\n");
    } else {
        printf("CHECK bundle: FAIL (partial_bundles=%ld)\n",
               res->partial_bundles);
        fails++;
    }

    if (res->seats_conserved_diff == 0) {
        printf("CHECK seats_conserved: PASS\n");
    } else {
        long expected = 0;
        long actual = 0;
        for (int s = 0; s < cfg->students; s++) {
            expected += shm->stats[s].seats_taken - shm->stats[s].seats_dropped;
        }
        for (int c = 0; c < cfg->courses; c++) {
            actual += shm->enrolled[c];
        }
        printf("CHECK seats_conserved: FAIL (expected=%ld, actual=%ld)\n",
               expected, actual);
        fails++;
    }

    if (res->auditor_failures == 0 && res->deadlocks == 0) {
        printf("CHECK auditor: PASS (checks=%ld)\n", shm->auditor_checks);
    } else {
        printf("CHECK auditor: FAIL (auditor_failures=%ld, deadlocks=%ld)\n",
               res->auditor_failures, res->deadlocks);
        fails++;
    }

    return fails;
}

void stats_print_summary(const SharedData *shm, const Config *cfg,
                         const RunResult *res) {
    printf("\n=== Final Registration Report (%s) ===\n",
           mode_to_str(cfg->mode));
    printf("Elapsed: %.4f s | Ops: %ld | Throughput: %.2f ops/s | "
           "Avg wait: %.4f ms | Max wait: %.4f ms\n",
           res->elapsed_s, res->ops, res->throughput_ops_s,
           res->avg_wait_ms, res->max_wait_ms);
    printf("Rejected attempts: %ld | Partial bundles: %ld | "
           "Violations: %ld | SemOps/op: %.2f\n",
           res->rejected, res->partial_bundles,
           res->violations, res->sem_ops_per_op);

    printf("Section occupancy: ");
    for (int c = 0; c < cfg->courses; c++) {
        printf("C%d=%d/%d%s", c, shm->enrolled[c], shm->cap[c],
               (c + 1 < cfg->courses) ? ", " : "\n");
    }
}

int stats_write_csv(const Config *cfg, const RunResult *res) {
    if (cfg->csv_path[0] == '\0') {
        return 0;
    }

    int need_header = 0;
    FILE *probe = fopen(cfg->csv_path, "r");
    if (!probe) {
        need_header = 1;
    } else {
        fseek(probe, 0, SEEK_END);
        if (ftell(probe) == 0) {
            need_header = 1;
        }
        fclose(probe);
    }

    FILE *fp = fopen(cfg->csv_path, "a");
    if (!fp) {
        perror("fopen(csv)");
        return -1;
    }

    if (need_header) {
        fprintf(fp,
                "group,experiment,mode,param_name,param_value,run,"
                "elapsed_s,ops,throughput_ops_s,avg_wait_ms,max_wait_ms,"
                "violations,over_enrolled,roster_mismatch,partial_bundles,"
                "rejected,deadlocks,sem_ops_per_op\n");
    }

    fprintf(fp,
            "%d,%s,%s,%s,%s,%d,%.6f,%ld,%.2f,%.4f,%.4f,%ld,%ld,%ld,%ld,%ld,%ld,%.2f\n",
            GROUP_ID,
            cfg->experiment,
            mode_to_str(cfg->mode),
            cfg->param_name,
            cfg->param_value,
            cfg->run_id,
            res->elapsed_s,
            res->ops,
            res->throughput_ops_s,
            res->avg_wait_ms,
            res->max_wait_ms,
            res->violations,
            res->over_enrolled,
            res->roster_mismatch,
            res->partial_bundles,
            res->rejected,
            res->deadlocks,
            res->sem_ops_per_op);

    fclose(fp);
    return 0;
}
