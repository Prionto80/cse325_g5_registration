# CSE325 Group Project 5: University Course Registration Rush

**Course:** CSE325 — Operating Systems (Fall 2026)  
**Group:** 5 of 9  
**Platform:** Linux / WSL2, C11 (`gcc -Wall -Wextra -O0 -g`)

## Repository Layout

```text
CSE325_G5_registration/
|-- .gitignore
|-- Makefile
|-- README.md
|-- include/
|   |-- common.h          # Shared memory structs, constants, IPC & stats prototypes
|   `-- monitor.h         # Hoare (signal-and-wait) monitor interface
|-- src/
|   |-- monitor.c         # Hoare monitor built from POSIX shared-memory semaphores
|   |-- ipc.c             # POSIX shm, POSIX global lock, System V semaphore set, FIFO, cleanup
|   |-- stats.c           # Monotonic timing, CHECK invariants, final summary, CSV output
|   |-- main.c            # Registrar coordinator (CLI parsing + process orchestration)
|   |-- student.c         # Student worker processes (semaphore & monitor modes)
|   `-- auditor.c         # Auditor worker process (50 ms invariant checks -> FIFO)
|-- scripts/
|   `-- run_experiments.sh
|-- results/
`-- report/
    `-- screenshots/
```

## Build, Run, and Test

```bash
make          # Compiles ./registration with -std=c11 -Wall -Wextra -O0 -g
make run      # Runs default demo (-mode=atomic -verbose)
make test     # Runs global, percourse, atomic, and monitor modes; prints CHECK lines
make clean    # Removes binaries, object files, audit.txt, and leftover IPC objects
```

## Command-Line Options

| Option | Meaning | Default |
|---|---|---|
| `-mode=NAME` | `nosync`, `global`, `percourse`, `atomic_bad`, `atomic`, `monitor` | `atomic` |
| `-seconds=T` | Run duration in seconds | `2` |
| `-items=N` | Run until `N` work items are done (`0` = use `-seconds`) | `0` |
| `-seed=S` | Random seed for reproducible runs | `325` |
| `-csv=FILE` | Append one CSV result row to `FILE` | (none) |
| `-verbose` | Print detailed events (keep off during experiments) | off |
| `-students=S` | Number of student processes | `32` |
| `-courses=C` | Number of course sections (capacity 40 each) | `20` |
| `-hot=h` | Probability a choice selects popular section `0` | `0.3` |
| `-db-us=X` | Simulated critical-section DB delay in microseconds | `10` |
| `-timeout=SEC` | Deadlock detection timeout for `atomic_bad` | `3` |

## Team Division (3 Members)

1. **Md.Hasibul Alam (Core Infrastructure, IPC, Monitor Library & Invariants):**
   - `.gitignore`, `Makefile`, `README.md`, `include/common.h`, `include/monitor.h`
   - `src/monitor.c` (Hoare signal-and-wait monitor library + sem-op counter)
   - `src/ipc.c` (POSIX shm, POSIX unnamed semaphore, System V semaphore set, `/tmp/cse325_g5_audit` FIFO, signal/exit cleanup)
   - `src/stats.c` (`CLOCK_MONOTONIC` timing, 5 `CHECK` invariants, summary report, 18-column CSV writer)
   - `src/main.c` CLI argument parser and smoke-test harness
2. **Md.Muktadirul Haque (Registrar Orchestration & Semaphore Modes):**
   - `src/main.c` (`fork()` students & auditor, FIFO -> `audit.txt`, `alarm()` deadlock detection for `atomic_bad`, `waitpid()` cleanup)
   - `src/student.c` (`nosync`, `global`, `percourse`, `atomic_bad`, `atomic`, bundle selection with `-hot`, 5% drop, wait time & DB delay)
3. **Dibakar Chakraborty (Auditor, Monitor Mode & Experiments):**
   - `src/auditor.c` (50 ms consistent snapshot across modes, S1/S2/S3 invariant checks, FIFO output)
   - `src/student.c` (`monitor` mode: `register_bundle()`, `drop()`, optional Bonus FIFO wait queue on `seat_free[c]`)
   - `scripts/run_experiments.sh` & `results/E1.csv`–`E5.csv`

## Sample Output (after all parts are completed)

```text
CHECK capacity: PASS
CHECK roster: PASS
CHECK bundle: PASS
CHECK seats_conserved: PASS
CHECK auditor: PASS (checks=40)
```
