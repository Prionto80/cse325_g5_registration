#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t alarm_fired = 0;

static void handle_deadlock_alarm(int sig) {
    (void)sig;
    alarm_fired = 1;
    ipc_set_terminate();
}

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  -mode=NAME       nosync | global | percourse | atomic_bad | atomic | monitor\n"
            "  -seconds=T       run duration in seconds (default %d)\n"
            "  -items=N         stop after N total bundle attempts (0 = use -seconds)\n"
            "  -seed=S          random seed (default %d)\n"
            "  -csv=FILE        append result row to CSV file\n"
            "  -verbose         print every event (off during experiments)\n"
            "  -students=S      number of student processes (default %d, max %d)\n"
            "  -courses=C       number of course sections (default %d, max %d)\n"
            "  -hot=h           probability a choice is popular section 0 (default %.1f)\n"
            "  -db-us=X         critical-section delay in microseconds (default %d)\n"
            "  -timeout=SEC     deadlock timeout for atomic_bad (default %d)\n"
            "  -experiment=NAME experiment label for CSV (default custom)\n"
            "  -param-name=NAME parameter name for CSV (default none)\n"
            "  -param-value=VAL parameter value for CSV (default 0)\n"
            "  -run=K           run number for CSV (default 1)\n",
            prog, DEFAULT_SECONDS, DEFAULT_SEED, DEFAULT_STUDENTS, MAX_STUDENTS,
            DEFAULT_COURSES, MAX_COURSES, DEFAULT_HOT, DEFAULT_DB_US,
            DEFAULT_TIMEOUT_SEC);
}

static void init_default_config(Config *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode        = MODE_ATOMIC;
    cfg->students    = DEFAULT_STUDENTS;
    cfg->courses     = DEFAULT_COURSES;
    cfg->capacity    = DEFAULT_CAPACITY;
    cfg->hot         = DEFAULT_HOT;
    cfg->db_us       = DEFAULT_DB_US;
    cfg->seconds     = DEFAULT_SECONDS;
    cfg->items       = DEFAULT_ITEMS;
    cfg->seed        = DEFAULT_SEED;
    cfg->verbose     = 0;
    cfg->timeout_sec = DEFAULT_TIMEOUT_SEC;
    snprintf(cfg->experiment, sizeof(cfg->experiment), "custom");
    snprintf(cfg->param_name, sizeof(cfg->param_name), "none");
    snprintf(cfg->param_value, sizeof(cfg->param_value), "0");
    cfg->run_id = 1;
}

static int parse_args(int argc, char **argv, Config *cfg) {
    init_default_config(cfg);

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (arg[0] == '-' && arg[1] == '-') {
            arg++; /* allow --flag as well as -flag */
        }

        if (strncmp(arg, "-mode=", 6) == 0) {
            if (str_to_mode(arg + 6, &cfg->mode) != 0) {
                fprintf(stderr, "Unknown mode: %s\n", arg + 6);
                return -1;
            }
        } else if (strncmp(arg, "-seconds=", 9) == 0) {
            cfg->seconds = atoi(arg + 9);
        } else if (strncmp(arg, "-items=", 7) == 0) {
            cfg->items = atol(arg + 7);
        } else if (strncmp(arg, "-seed=", 6) == 0) {
            cfg->seed = (unsigned int)strtoul(arg + 6, NULL, 10);
        } else if (strncmp(arg, "-csv=", 5) == 0) {
            snprintf(cfg->csv_path, sizeof(cfg->csv_path), "%s", arg + 5);
        } else if (strcmp(arg, "-verbose") == 0) {
            cfg->verbose = 1;
        } else if (strncmp(arg, "-students=", 10) == 0) {
            cfg->students = atoi(arg + 10);
        } else if (strncmp(arg, "-courses=", 9) == 0) {
            cfg->courses = atoi(arg + 9);
        } else if (strncmp(arg, "-hot=", 5) == 0) {
            cfg->hot = atof(arg + 5);
        } else if (strncmp(arg, "-db-us=", 7) == 0) {
            cfg->db_us = atoi(arg + 7);
        } else if (strncmp(arg, "-timeout=", 9) == 0) {
            cfg->timeout_sec = atoi(arg + 9);
        } else if (strncmp(arg, "-experiment=", 12) == 0) {
            snprintf(cfg->experiment, sizeof(cfg->experiment), "%s", arg + 12);
        } else if (strncmp(arg, "-param-name=", 12) == 0) {
            snprintf(cfg->param_name, sizeof(cfg->param_name), "%s", arg + 12);
        } else if (strncmp(arg, "-param-value=", 13) == 0) {
            snprintf(cfg->param_value, sizeof(cfg->param_value), "%s", arg + 13);
        } else if (strncmp(arg, "-run=", 5) == 0) {
            cfg->run_id = atoi(arg + 5);
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return -1;
        }
    }

    if (cfg->students < 1 || cfg->students > MAX_STUDENTS ||
        cfg->courses < BUNDLE_SIZE || cfg->courses > MAX_COURSES) {
        fprintf(stderr, "Invalid students (%d) or courses (%d) range.\n",
                cfg->students, cfg->courses);
        return -1;
    }

    return 0;
}

int main(int argc, char **argv) {
    Config cfg;
    if (parse_args(argc, argv, &cfg) != 0) {
        print_usage(argv[0]);
        return 1;
    }

    setvbuf(stdout, NULL, _IONBF, 0);
    ipc_install_signal_handlers();

    int shm_fd = -1;
    SharedData *shm = ipc_create(&cfg, &shm_fd);
    if (!shm) {
        return 1;
    }

    struct timespec t_start, t_end;
    stats_now(&t_start);

    int fifo_fd = open(AUDIT_FIFO_PATH, O_RDONLY | O_NONBLOCK);
    if (fifo_fd == -1) {
        perror("open(audit fifo)");
        ipc_destroy(shm, shm_fd, 1);
        return 1;
    }
    FILE *audit_log = fopen(AUDIT_LOG_PATH, "w");
    if (!audit_log) {
        perror("fopen(audit log)");
        close(fifo_fd);
        ipc_destroy(shm, shm_fd, 1);
        return 1;
    }

    pid_t children[MAX_STUDENTS + 1];
    int is_student[MAX_STUDENTS + 1];
    int child_count = 0, student_count = 0;
    pid_t auditor = fork();
    if (auditor == 0) _exit(auditor_run(shm, &cfg) == 0 ? 0 : 1);
    if (auditor > 0) {
        children[child_count] = auditor;
        is_student[child_count++] = 0;
    } else {
        perror("fork(auditor)");
        shm->stop_flag = 1;
    }

    for (int sid = 0; sid < cfg.students && auditor > 0 &&
         !ipc_should_terminate(); sid++) {
        pid_t child = fork();
        if (child == 0) _exit(student_run(shm, &cfg, sid) == 0 ? 0 : 1);
        if (child < 0) {
            perror("fork(student)");
            shm->stop_flag = 1;
            break;
        }
        children[child_count] = child;
        is_student[child_count++] = 1;
        student_count++;
    }

    if (cfg.mode == MODE_ATOMIC_BAD && student_count > 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = handle_deadlock_alarm;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGALRM, &sa, NULL);
        alarm((unsigned)cfg.timeout_sec);
    }

    int alive = child_count;
    char audit_buf[8192];
    int termination_sent = 0;
    while (alive > 0) {
        if (ipc_should_terminate() && !termination_sent) {
            if (alarm_fired && cfg.mode == MODE_ATOMIC_BAD) shm->deadlock_detected = 1;
            shm->stop_flag = 1;
            for (int i = 0; i < child_count; i++)
                if (children[i] > 0) (void)kill(children[i], SIGTERM);
            termination_sent = 1;
        }

        for (int i = 0; i < child_count; i++) {
            if (children[i] <= 0) continue;
            int status;
            pid_t ended = waitpid(children[i], &status, WNOHANG);
            if (ended == children[i] || (ended == -1 && errno == ECHILD)) {
                if (is_student[i]) student_count--;
                children[i] = -1;
                alive--;
            }
        }
        if (student_count == 0) shm->stop_flag = 1;

        ssize_t bytes;
        while ((bytes = read(fifo_fd, audit_buf, sizeof(audit_buf))) > 0)
            (void)fwrite(audit_buf, 1, (size_t)bytes, audit_log);
        if (alive > 0) {
            struct pollfd pfd = { fifo_fd, POLLIN, 0 };
            (void)poll(&pfd, 1, 20);
        }
    }
    alarm(0);
    shm->stop_flag = 1;
    if (student_count > 0) {
        for (int i = 0; i < child_count; i++)
            if (children[i] > 0 && is_student[i]) (void)kill(children[i], SIGTERM);
    }
    /* Every spawned child has been reaped; drain any final auditor records. */
    ssize_t bytes;
    while ((bytes = read(fifo_fd, audit_buf, sizeof(audit_buf))) > 0)
        (void)fwrite(audit_buf, 1, (size_t)bytes, audit_log);
    fclose(audit_log);
    close(fifo_fd);

    stats_now(&t_end);
    double elapsed_s = stats_elapsed_sec(&t_start, &t_end);

    RunResult res;
    stats_evaluate(shm, &cfg, elapsed_s, &res);
    int fails = stats_print_checks(shm, &cfg, &res);
    stats_print_summary(shm, &cfg, &res);
    stats_write_csv(&cfg, &res);

    ipc_destroy(shm, shm_fd, 1);
    return (fails == 0) ? 0 : 1;
}
