#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <time.h>

/*
 * Per-process semaphore operation counter for Experiment E5.
 * Each child process tracks its own sem_wait/sem_post calls and adds
 * the total to its StudentStats slot before exiting.
 */
static unsigned long long g_sem_ops = 0;

unsigned long long mon_get_sem_ops(void) {
    return g_sem_ops;
}

void mon_reset_sem_ops(void) {
    g_sem_ops = 0;
}

void mon_add_sem_ops(unsigned long long n) {
    g_sem_ops += n;
}

static int sem_wait_counted(sem_t *s) {
    while (sem_wait(s) == -1) {
        if (errno == EINTR) {
            if (ipc_should_terminate()) return -1;
            continue;
        }
        perror("monitor sem_wait");
        return -1;
    }
    g_sem_ops++;
    return 0;
}

static void sem_post_counted(sem_t *s) {
    if (sem_post(s) == -1) {
        perror("monitor sem_post");
        return;
    }
    g_sem_ops++;
}

void mon_init(monitor_t *m) {
    if (!m) {
        return;
    }
    if (sem_init(&m->mutex, 1, 1) == -1) {
        perror("sem_init(monitor.mutex)");
    }
    if (sem_init(&m->next, 1, 0) == -1) {
        perror("sem_init(monitor.next)");
    }
    m->next_count = 0;
}

void mon_destroy(monitor_t *m) {
    if (!m) {
        return;
    }
    sem_destroy(&m->mutex);
    sem_destroy(&m->next);
}

int mon_enter(monitor_t *m) {
    return sem_wait_counted(&m->mutex);
}

void mon_leave(monitor_t *m) {
    if (m->next_count > 0) {
        sem_post_counted(&m->next);
    } else {
        sem_post_counted(&m->mutex);
    }
}

void cond_init(cond_t *c) {
    if (!c) {
        return;
    }
    if (sem_init(&c->sem, 1, 0) == -1) {
        perror("sem_init(cond.sem)");
    }
    c->count = 0;
}

void cond_destroy(cond_t *c) {
    if (!c) {
        return;
    }
    sem_destroy(&c->sem);
}

void cond_wait(monitor_t *m, cond_t *c) {
    c->count++;
    if (m->next_count > 0) {
        sem_post_counted(&m->next);
    } else {
        sem_post_counted(&m->mutex);
    }
    sem_wait_counted(&c->sem);
    c->count--;
}

void cond_signal(monitor_t *m, cond_t *c) {
    if (c->count > 0) {
        m->next_count++;
        sem_post_counted(&c->sem);
        sem_wait_counted(&m->next);
        m->next_count--;
    }
}

int cond_timedwait(monitor_t *m, cond_t *c, long ms) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == -1) {
        perror("clock_gettime(CLOCK_REALTIME)");
        return -1;
    }

    long add_sec = ms / 1000;
    long add_ns  = (ms % 1000) * 1000000L;
    ts.tv_sec  += add_sec;
    ts.tv_nsec += add_ns;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    c->count++;
    if (m->next_count > 0) {
        sem_post_counted(&m->next);
    } else {
        sem_post_counted(&m->mutex);
    }

    int rc;
    while ((rc = sem_timedwait(&c->sem, &ts)) == -1 && errno == EINTR) {
        continue;
    }

    if (rc == 0) {
        g_sem_ops++;
        c->count--;
        return 0;
    }

    if (errno == ETIMEDOUT) {
        /*
         * Handle timeout vs late signal race: if a signaller already posted
         * c->sem right as our timer expired, claim that token and preserve
         * Hoare ownership handoff so the signaller on m->next is not stranded.
         */
        if (sem_trywait(&c->sem) == 0) {
            g_sem_ops++;
            c->count--;
            return 0;
        }
        sem_wait_counted(&m->mutex);
        c->count--;
        errno = ETIMEDOUT;
        return -1;
    }

    perror("sem_timedwait");
    sem_wait_counted(&m->mutex);
    c->count--;
    return -1;
}
