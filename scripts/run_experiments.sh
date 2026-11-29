#!/usr/bin/env bash
set -euo pipefail

# Automated Experiments E1-E5 (5 repeats per configuration, -verbose off).
make

mkdir -p results
rm -f results/E1.csv results/E2.csv results/E3.csv results/E4.csv results/E5.csv

echo "Running Experiment E1 (nosync vs global: race window & correctness)..."
for mode in nosync global; do
  for s in 2 4 8 16 32; do
    for db in 0 10; do
      for run in 1 2 3 4 5; do
        ./registration -mode="$mode" -students="$s" -db-us="$db" -seconds=2 \
          -seed=$((325 + run)) -experiment=E1 -param-name="S_db" \
          -param-value="${s}_${db}" -run="$run" -csv=results/E1.csv >/dev/null || true
      done
    done
  done
done

echo "Running Experiment E2 (scalability across synchronization modes)..."
for mode in global percourse atomic monitor; do
  for s in 2 4 8 16 32 64; do
    for run in 1 2 3 4 5; do
      ./registration -mode="$mode" -students="$s" -courses=20 -hot=0.3 \
        -db-us=10 -seconds=2 -seed=$((325 + run)) -experiment=E2 \
        -param-name="students" -param-value="$s" -run="$run" \
        -csv=results/E2.csv >/dev/null || true
    done
  done
done

echo "Running Experiment E3 (hot-spot contention on section 0)..."
for mode in global percourse atomic monitor; do
  for h in 0.0 0.1 0.3 0.5 0.8; do
    for run in 1 2 3 4 5; do
      ./registration -mode="$mode" -students=32 -courses=20 -hot="$h" \
        -db-us=10 -seconds=2 -seed=$((325 + run)) -experiment=E3 \
        -param-name="hot" -param-value="$h" -run="$run" \
        -csv=results/E3.csv >/dev/null || true
    done
  done
done

echo "Running Experiment E4 (deadlock detection: atomic_bad vs atomic)..."
for mode in atomic_bad atomic; do
  for s in 4 8 16 32; do
    for run in 1 2 3 4 5; do
      ./registration -mode="$mode" -students="$s" -courses=10 -hot=0.3 \
        -db-us=10 -seconds=2 -timeout=2 -seed=$((325 + run)) -experiment=E4 \
        -param-name="students" -param-value="$s" -run="$run" \
        -csv=results/E4.csv >/dev/null || true
    done
  done
done

echo "Running Experiment E5 (synchronization overhead: sem_ops_per_op)..."
for mode in global atomic monitor; do
  for s in 4 16 32; do
    for db in 0 10; do
      for run in 1 2 3 4 5; do
        ./registration -mode="$mode" -students="$s" -courses=20 -hot=0.3 \
          -db-us="$db" -items=200 -seed=$((325 + run)) -experiment=E5 \
          -param-name="S_db" -param-value="${s}_${db}" -run="$run" \
          -csv=results/E5.csv >/dev/null || true
      done
    done
  done
done

echo "All experiments complete. Results written to results/E1.csv .. results/E5.csv."
