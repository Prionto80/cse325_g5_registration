#ifndef MONITOR_H
#define MONITOR_H

#include <semaphore.h>

/*
 * Hoare-style (signal-and-wait) monitor built from POSIX unnamed semaphores
 * living in shared memory (Silberschatz, Section 6.7).
 */
typedef struct {
    sem_t mutex;      /* 1: one process inside the monitor */
    sem_t next;       /* 0: signallers wait here */
    int   next_count; /* number of signallers waiting on next */
} monitor_t;

typedef struct {
    sem_t sem;        /* 0: processes waiting on this condition */
    int   count;      /* number of processes waiting on this condition */
} cond_t;

/* Core monitor interface (Section 7) */
void mon_init(monitor_t *m);
int mon_enter(monitor_t *m);
void mon_leave(monitor_t *m);
void cond_init(cond_t *c);
void cond_wait(monitor_t *m, cond_t *c);
void cond_signal(monitor_t *m, cond_t *c);
int  cond_timedwait(monitor_t *m, cond_t *c, long ms);

/* Cleanup helpers */
void mon_destroy(monitor_t *m);
void cond_destroy(cond_t *c);

/* Per-process semaphore operation counter for Experiment E5 */
unsigned long long mon_get_sem_ops(void);
void mon_reset_sem_ops(void);
void mon_add_sem_ops(unsigned long long n);

#endif /* MONITOR_H */
