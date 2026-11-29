#include "common.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int snapshot_enter(SharedData *shm, SyncMode mode) {
    if (mode == MODE_GLOBAL) return ipc_posix_wait(&shm->global_lock);
    if (mode == MODE_PERCOURSE || mode == MODE_ATOMIC || mode == MODE_ATOMIC_BAD)
        return ipc_sysv_lock_all(shm->sem_set_id, shm->num_courses);
    if (mode == MODE_MONITOR) {
        return mon_enter(&shm->reg_monitor);
    }
    return 0;
}

static void snapshot_leave(SharedData *shm, SyncMode mode) {
    if (mode == MODE_GLOBAL) {
        (void)ipc_posix_post(&shm->global_lock);
    } else if (mode == MODE_PERCOURSE || mode == MODE_ATOMIC ||
               mode == MODE_ATOMIC_BAD) {
        (void)ipc_sysv_unlock_all(shm->sem_set_id, shm->num_courses);
    } else if (mode == MODE_MONITOR) {
        mon_leave(&shm->reg_monitor);
    }
}

static void audit_once(SharedData *shm, const Config *cfg, int fd) {
    int locked = snapshot_enter(shm, cfg->mode) == 0;
    if (!locked) return;

    long over_enrolled = 0, roster_mismatch = 0, partial_students = 0;
    for (int c = 0; c < cfg->courses; c++) {
        if (shm->enrolled[c] > shm->cap[c])
            over_enrolled += shm->enrolled[c] - shm->cap[c];
        int count = 0;
        for (int s = 0; s < cfg->students; s++)
            if (shm->roster[c][s]) count++;
        if (count != shm->enrolled[c]) roster_mismatch++;
    }

    if (cfg->mode == MODE_GLOBAL || cfg->mode == MODE_ATOMIC ||
        cfg->mode == MODE_ATOMIC_BAD || cfg->mode == MODE_MONITOR) {
        for (int s = 0; s < cfg->students; s++) {
            int current = 0;
            for (int c = 0; c < cfg->courses; c++)
                if (shm->roster[c][s]) current++;
            /* Drops remove a seat; add them back to check transaction atomicity. */
            if ((current + shm->stats[s].seats_dropped) % BUNDLE_SIZE != 0)
                partial_students++;
        }
    }

    int failed = over_enrolled || roster_mismatch || partial_students;
    shm->auditor_checks++;
    if (failed) shm->auditor_failures++;
    long check_no = shm->auditor_checks;
    snapshot_leave(shm, cfg->mode);

    char line[256];
    int len = snprintf(line, sizeof(line),
        "audit=%ld mode=%s over_enrolled=%ld roster_mismatch=%ld partial_students=%ld\n",
        check_no, mode_to_str(cfg->mode), over_enrolled, roster_mismatch,
        partial_students);
    if (len > 0) {
        size_t offset = 0;
        while (offset < (size_t)len) {
            ssize_t written = write(fd, line + offset, (size_t)len - offset);
            if (written > 0) offset += (size_t)written;
            else if (written == -1 && errno == EINTR) {
                if (ipc_should_terminate()) return;
            } else return;
        }
    }
}

int auditor_run(SharedData *shm, const Config *cfg) {
    if (!shm || !cfg) return -1;
    int fd;
    do { fd = open(AUDIT_FIFO_PATH, O_WRONLY); }
    while (fd == -1 && errno == EINTR && !ipc_should_terminate());
    if (fd == -1) return -1;

    const struct timespec interval = {
        AUDIT_INTERVAL_MS / 1000,
        (AUDIT_INTERVAL_MS % 1000) * 1000000L
    };
    do {
        audit_once(shm, cfg, fd);
        if (shm->stop_flag || ipc_should_terminate()) break;
        struct timespec remaining = interval;
        while (nanosleep(&remaining, &remaining) == -1 && errno == EINTR) {
            if (ipc_should_terminate()) break;
        }
    } while (!shm->stop_flag && !ipc_should_terminate());

    close(fd);
    return 0;
}
