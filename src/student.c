#include "common.h"

#include <stdlib.h>

static int contains(const int *items, int count, int value) {
    for (int i = 0; i < count; i++) {
        if (items[i] == value) return 1;
    }
    return 0;
}

static void choose_bundle(const Config *cfg, int bundle[BUNDLE_SIZE],
                          unsigned int *seed) {
    int count = 0;
    if ((double)rand_r(seed) / (double)RAND_MAX < cfg->hot) {
        bundle[count++] = 0;
    } else {
        bundle[count++] = 1 + (int)(rand_r(seed) % (unsigned int)(cfg->courses - 1));
    }
    while (count < BUNDLE_SIZE) {
        int section = (int)(rand_r(seed) % (unsigned int)cfg->courses);
        if (!contains(bundle, count, section)) bundle[count++] = section;
    }
}

static void record_wait(StudentStats *stats,
                        const struct timespec *started) {
    struct timespec ended;
    stats_now(&ended);
    unsigned long long ns = stats_elapsed_ns(started, &ended);
    stats->total_wait_ns += ns;
    if (ns > stats->max_wait_ns) stats->max_wait_ns = ns;
}

static void wq_push(SharedData *shm, int c, int sid) {
    if (shm->wq_count[c] >= MAX_STUDENTS) return;
    shm->wait_queue[c][shm->wq_tail[c]] = sid;
    shm->wq_tail[c] = (shm->wq_tail[c] + 1) % MAX_STUDENTS;
    shm->wq_count[c]++;
}

static int wq_is_head(const SharedData *shm, int c, int sid) {
    return shm->wq_count[c] > 0 && shm->wait_queue[c][shm->wq_head[c]] == sid;
}

static void wq_remove(SharedData *shm, int c, int sid) {
    int count = shm->wq_count[c];
    for (int i = 0; i < count; i++) {
        int idx = (shm->wq_head[c] + i) % MAX_STUDENTS;
        if (shm->wait_queue[c][idx] == sid) {
            for (int j = i; j < count - 1; j++) {
                int dst = (shm->wq_head[c] + j) % MAX_STUDENTS;
                int src = (shm->wq_head[c] + j + 1) % MAX_STUDENTS;
                shm->wait_queue[c][dst] = shm->wait_queue[c][src];
            }
            shm->wq_tail[c] = (shm->wq_tail[c] - 1 + MAX_STUDENTS) % MAX_STUDENTS;
            shm->wq_count[c]--;
            return;
        }
    }
}

static int monitor_count_waiting(const SharedData *shm, int num_courses) {
    int total = 0;
    for (int c = 0; c < num_courses; c++) {
        total += shm->wq_count[c];
    }
    return total;
}

static int monitor_count_finished(const SharedData *shm, const Config *cfg) {
    if (cfg->items <= 0) return 0;
    int finished = 0;
    for (int s = 0; s < cfg->students; s++) {
        if (shm->stats[s].ops_completed >= cfg->items) finished++;
    }
    return finished;
}

static void monitor_notify_exit(SharedData *shm, const Config *cfg) {
    if (mon_enter(&shm->reg_monitor) == -1) return;
    if (cfg->items <= 0) {
        shm->stop_flag = 1;
    }
    int waiting = monitor_count_waiting(shm, cfg->courses);
    int finished = monitor_count_finished(shm, cfg);
    if (shm->stop_flag || waiting + finished >= cfg->students) {
        for (int c = 0; c < cfg->courses; c++) {
            if (shm->wq_count[c] > 0) {
                cond_signal(&shm->reg_monitor, &shm->seat_free[c]);
            }
        }
    }
    mon_leave(&shm->reg_monitor);
}

/* These procedures are the only monitor-mode registration/drop paths. */
static int monitor_register(SharedData *shm, const Config *cfg, int sid,
                            const int bundle[BUNDLE_SIZE],
                            StudentStats *stats) {
    struct timespec started, entered;
    stats_now(&started);
    if (mon_enter(&shm->reg_monitor) == -1) return -1;
    stats_now(&entered);
    unsigned long long wait_ns = stats_elapsed_ns(&started, &entered);

    stats_sleep_us(cfg->db_us);
    if (ipc_should_terminate() || shm->stop_flag) {
        stats->total_wait_ns += wait_ns;
        if (wait_ns > stats->max_wait_ns) stats->max_wait_ns = wait_ns;
        mon_leave(&shm->reg_monitor);
        return -1;
    }

    int already_enrolled = 0;
    int wait_c = -1;
    for (int i = 0; i < BUNDLE_SIZE; i++) {
        int c = bundle[i];
        if (shm->roster[c][sid]) {
            already_enrolled = 1;
            break;
        }
        if (wait_c == -1 &&
            (shm->enrolled[c] >= shm->cap[c] || shm->wq_count[c] > 0)) {
            wait_c = c;
        }
    }

    /* FIFO waiting list on seat_free[wait_c]: wait in arrival order if full. */
    if (!already_enrolled && wait_c != -1) {
        int waiting = monitor_count_waiting(shm, cfg->courses);
        int finished = monitor_count_finished(shm, cfg);
        if (waiting + finished + 1 < cfg->students) {
            struct timespec wq_start, wq_end;
            stats_now(&wq_start);
            wq_push(shm, wait_c, sid);
            int relayed = 0;
            while (!ipc_should_terminate() && !shm->stop_flag &&
                   (monitor_count_waiting(shm, cfg->courses) +
                    monitor_count_finished(shm, cfg) < cfg->students) &&
                   (shm->enrolled[wait_c] >= shm->cap[wait_c] ||
                    !wq_is_head(shm, wait_c, sid))) {
                if (shm->enrolled[wait_c] < shm->cap[wait_c] &&
                    !wq_is_head(shm, wait_c, sid) &&
                    !relayed && shm->seat_free[wait_c].count > 0) {
                    relayed = 1;
                    cond_signal(&shm->reg_monitor, &shm->seat_free[wait_c]);
                    continue;
                }
                cond_wait(&shm->reg_monitor, &shm->seat_free[wait_c]);
                relayed = 0;
            }
            wq_remove(shm, wait_c, sid);
            stats_now(&wq_end);
            wait_ns += stats_elapsed_ns(&wq_start, &wq_end);
        }
    }

    stats->total_wait_ns += wait_ns;
    if (wait_ns > stats->max_wait_ns) stats->max_wait_ns = wait_ns;

    if (ipc_should_terminate() || shm->stop_flag) {
        if (wait_c != -1 && shm->wq_count[wait_c] > 0) {
            cond_signal(&shm->reg_monitor, &shm->seat_free[wait_c]);
        }
        mon_leave(&shm->reg_monitor);
        return -1;
    }

    int can_register = !already_enrolled;
    for (int i = 0; i < BUNDLE_SIZE && can_register; i++) {
        int c = bundle[i];
        if (shm->enrolled[c] >= shm->cap[c] || shm->roster[c][sid]) {
            can_register = 0;
        }
    }
    int enrolled = 0;
    if (can_register) {
        for (int i = 0; i < BUNDLE_SIZE; i++) {
            int c = bundle[i];
            shm->enrolled[c]++;
            shm->roster[c][sid] = 1;
            enrolled++;
        }
        stats->seats_taken += (long)enrolled;
    } else {
        stats->rejected_attempts++;
    }

    if (wait_c != -1 && shm->wq_count[wait_c] > 0 &&
        (shm->enrolled[wait_c] < shm->cap[wait_c] ||
         monitor_count_waiting(shm, cfg->courses) +
         monitor_count_finished(shm, cfg) >= cfg->students)) {
        cond_signal(&shm->reg_monitor, &shm->seat_free[wait_c]);
    }
    mon_leave(&shm->reg_monitor);
    return enrolled;
}

static int monitor_drop(SharedData *shm, int sid, int section,
                        StudentStats *stats) {
    if (mon_enter(&shm->reg_monitor) == -1) return -1;
    int dropped = 0;
    if (shm->roster[section][sid]) {
        shm->roster[section][sid] = 0;
        if (shm->enrolled[section] > 0) shm->enrolled[section]--;
        stats->seats_dropped++;
        dropped = 1;
        if (shm->wq_count[section] > 0) {
            cond_signal(&shm->reg_monitor, &shm->seat_free[section]);
        }
    }
    mon_leave(&shm->reg_monitor);
    return dropped;
}

static int lock_bundle(SharedData *shm, SyncMode mode,
                       const int bundle[BUNDLE_SIZE], int held[BUNDLE_SIZE],
                       int *held_count) {
    int order[BUNDLE_SIZE] = { bundle[0], bundle[1], bundle[2] };
    *held_count = 0;
    if (mode == MODE_ATOMIC) {
        for (int i = 0; i < BUNDLE_SIZE; i++) {
            for (int j = i + 1; j < BUNDLE_SIZE; j++) {
                if (order[j] < order[i]) {
                    int tmp = order[i]; order[i] = order[j]; order[j] = tmp;
                }
            }
        }
    }
    for (int i = 0; i < BUNDLE_SIZE; i++) {
        if (ipc_sysv_lock(shm->sem_set_id, order[i]) == -1) {
            for (int j = *held_count - 1; j >= 0; j--)
                (void)ipc_sysv_unlock(shm->sem_set_id, held[j]);
            *held_count = 0;
            return -1;
        }
        held[(*held_count)++] = order[i];
    }
    return 0;
}

static void unlock_bundle(SharedData *shm, int held[BUNDLE_SIZE],
                          int held_count) {
    for (int i = held_count - 1; i >= 0; i--)
        (void)ipc_sysv_unlock(shm->sem_set_id, held[i]);
}

static int register_semaphore_mode(SharedData *shm, const Config *cfg, int sid,
                                   const int bundle[BUNDLE_SIZE],
                                   unsigned int *seed, StudentStats *stats) {
    SyncMode mode = cfg->mode;
    int held[BUNDLE_SIZE] = { -1, -1, -1 }, held_count = 0;
    int locked_global = 0;
    struct timespec started;

    if (mode == MODE_GLOBAL) {
        stats_now(&started);
        if (ipc_posix_wait(&shm->global_lock) == -1) {
            stats->rejected_attempts++;
            return -1;
        }
        locked_global = 1;
        record_wait(stats, &started);
    } else if (mode == MODE_ATOMIC || mode == MODE_ATOMIC_BAD) {
        stats_now(&started);
        if (lock_bundle(shm, mode, bundle, held, &held_count) == -1) {
            record_wait(stats, &started);
            if (mode == MODE_ATOMIC_BAD) stats->rejected_attempts++;
            return -1;
        }
        record_wait(stats, &started);
    }

    int enrolled = 0;
    if (mode == MODE_PERCOURSE) {
        for (int i = 0; i < BUNDLE_SIZE; i++) {
            int c = bundle[i];
            stats_now(&started);
            if (ipc_sysv_lock(shm->sem_set_id, c) == -1) {
                record_wait(stats, &started);
                break;
            }
            record_wait(stats, &started);
            stats_sleep_us(cfg->db_us);
            if (ipc_should_terminate()) {
                (void)ipc_sysv_unlock(shm->sem_set_id, c);
                break;
            }
            if (shm->enrolled[c] < shm->cap[c] && !shm->roster[c][sid]) {
                shm->enrolled[c]++;
                shm->roster[c][sid] = 1;
                enrolled++;
                stats->seats_taken++;
            }
            (void)ipc_sysv_unlock(shm->sem_set_id, c);
        }
    } else if (mode == MODE_NOSYNC) {
        for (int i = 0; i < BUNDLE_SIZE; i++) {
            int c = bundle[i];
            int observed = shm->enrolled[c];
            int available = observed < shm->cap[c] && !shm->roster[c][sid];
            /* Widen the deliberate unsynchronized check-then-act race. */
            stats_sleep_us(cfg->db_us);
            if (available) {
                shm->enrolled[c] = observed + 1;
                shm->roster[c][sid] = 1;
                enrolled++;
                stats->seats_taken++;
            }
        }
    } else {
        stats_sleep_us(cfg->db_us);
        if (ipc_should_terminate()) {
            if (locked_global) (void)ipc_posix_post(&shm->global_lock);
            if (held_count) unlock_bundle(shm, held, held_count);
            return -1;
        }
        int can_register = 1;
        for (int i = 0; i < BUNDLE_SIZE; i++) {
            int c = bundle[i];
            if (shm->enrolled[c] >= shm->cap[c] || shm->roster[c][sid])
                can_register = 0;
        }
        if (can_register) {
            for (int i = 0; i < BUNDLE_SIZE; i++) {
                int c = bundle[i];
                shm->enrolled[c]++;
                shm->roster[c][sid] = 1;
                enrolled++;
            }
            stats->seats_taken += (long)enrolled;
        }
    }

    if (!enrolled) stats->rejected_attempts++;
    if (locked_global) (void)ipc_posix_post(&shm->global_lock);
    if (held_count) unlock_bundle(shm, held, held_count);

    /* Drop one randomly selected held section with probability five percent. */
    if ((double)rand_r(seed) / (double)RAND_MAX < 0.05) {
        int candidates[BUNDLE_SIZE], count = 0;
        for (int i = 0; i < BUNDLE_SIZE; i++) {
            int c = bundle[i];
            if (shm->roster[c][sid]) candidates[count++] = c;
        }
        if (count > 0) {
            int c = candidates[rand_r(seed) % (unsigned int)count];
            if (mode == MODE_GLOBAL) {
                if (ipc_posix_wait(&shm->global_lock) == 0) {
                    if (shm->roster[c][sid]) {
                        shm->roster[c][sid] = 0;
                        if (shm->enrolled[c] > 0) shm->enrolled[c]--;
                        stats->seats_dropped++;
                    }
                    (void)ipc_posix_post(&shm->global_lock);
                }
            } else if (mode == MODE_PERCOURSE || mode == MODE_ATOMIC ||
                       mode == MODE_ATOMIC_BAD) {
                if (ipc_sysv_lock(shm->sem_set_id, c) == 0) {
                    if (shm->roster[c][sid]) {
                        shm->roster[c][sid] = 0;
                        if (shm->enrolled[c] > 0) shm->enrolled[c]--;
                        stats->seats_dropped++;
                    }
                    (void)ipc_sysv_unlock(shm->sem_set_id, c);
                }
            }
        }
    }
    return enrolled;
}

int student_run(SharedData *shm, const Config *cfg, int student_id) {
    if (!shm || !cfg || student_id < 0 || student_id >= cfg->students) return -1;

    mon_reset_sem_ops();
    StudentStats *stats = &shm->stats[student_id];
    unsigned int seed = cfg->seed + (unsigned int)(student_id * 7919U);
    struct timespec started, now;
    stats_now(&started);

    long done = 0;
    while (!shm->stop_flag && !ipc_should_terminate()) {
        if (cfg->items > 0 && done >= cfg->items) break;
        stats_now(&now);
        if (cfg->items <= 0 &&
            stats_elapsed_sec(&started, &now) >= (double)cfg->seconds) break;

        int bundle[BUNDLE_SIZE];
        choose_bundle(cfg, bundle, &seed);
        if (cfg->mode == MODE_MONITOR) {
            if (monitor_register(shm, cfg, student_id, bundle, stats) < 0) {
                break;
            }
            if ((double)rand_r(&seed) / (double)RAND_MAX < 0.05) {
                int candidates[BUNDLE_SIZE], count = 0;
                for (int i = 0; i < BUNDLE_SIZE; i++)
                    if (shm->roster[bundle[i]][student_id])
                        candidates[count++] = bundle[i];
                if (count > 0)
                    (void)monitor_drop(shm, student_id,
                        candidates[rand_r(&seed) % (unsigned int)count], stats);
            }
        } else {
            (void)register_semaphore_mode(shm, cfg, student_id, bundle,
                                          &seed, stats);
        }
        stats->ops_completed++;
        done++;
        if (cfg->items <= 0) stats_sleep_us(1000);
    }

    if (cfg->mode == MODE_MONITOR) {
        monitor_notify_exit(shm, cfg);
    }
    stats->sem_ops = mon_get_sem_ops();
    return 0;
}
