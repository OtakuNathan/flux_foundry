# Runner reuse checks and prefilled executor drain

Median elapsed nanoseconds per operation, pinned to logical CPU 3. Each cell shows the control followed by commit `e70e30e`. Results are comparable within each host. The hosts also use different compiler versions.

| Workload | Raspberry Pi 4, GCC 14.2.0 | Ryzen 7 3700X, CachyOS, GCC 16.2.1 |
| --- | ---: | ---: |
| Normal runner, 20 synchronous transforms | 175.32 → 122.77 | 14.99 → 13.79 |
| Fast runner, 20 synchronous transforms | 35.20 → 36.01 | 11.65 → 11.01 |
| Prefilled executor, per task | 65.31 → 49.37 | 7.00 → 5.68 |

**Runner control.** Both builds use the headers from `e70e30e`. The control restores the Release reuse checks from `322ed72` and keeps the cancellation optimizations. Each runner is constructed once and warmed up with 20,000 calls. Every process runs seven fixed rounds of the synchronous lanes from [flow_perf.cpp](../../../../test/flow_perf.cpp). A round contains two million calls for the normal runner and three million for the fast runner. The table reports the median of six process medians per build, with default code alignment and alternating run order.

**Drain control.** This comparison uses the complete revisions `322ed72` and `e70e30e`. Each round prefills 1,024 tasks, requests shutdown, and times the consumer until it returns. Each process reports mean nanoseconds per task across 3,000 measured rounds after 100 warmup rounds. The table gives the median of six processes per revision. Queue filling and concurrent producers are outside the timed interval. [Drain probe](../../simple_drain.cpp)

The 3700X fast-runner result also held with explicit function and loop alignment. At 16 bytes the medians were 11.65 → 11.01 ns, and at 64 bytes they were 11.66 → 11.09 ns. The samples include both runners and all alignment settings. In the CSV, alignment 0 means compiler defaults. All sync processes produced the same final checksum, and all drain processes matched the expected task sum. [Process samples](samples.csv)

## Repeat on Linux

Run from the repository root with Python 3, GCC, GNU patch, tar and taskset. Set `cpu` to an available logical CPU. The preparation script writes the pinned headers and benchmark sources into a new temporary directory.

```bash
work=$(mktemp -d)
python3 bench/optimization_pass/results/2026-11-20-runner-drain/prepare.py "$work"
cd "$work"
cpu=3
for v in guard current; do
    g++ -std=c++14 -O3 -DNDEBUG -fwrapv -pthread -I"$v" sync.cpp -o "sync-$v"
done
for v in prior current; do
    g++ -std=c++14 -O3 -DNDEBUG -pthread -I"$v" drain.cpp -o "drain-$v"
done
for pair in 1 2 3 4 5 6; do
    if (( pair % 2 )); then order=(guard current); else order=(current guard); fi
    for v in "${order[@]}"; do taskset -c "$cpu" "./sync-$v"; done
done
for pair in 1 2 3 4 5 6; do
    if (( pair % 2 )); then order=(prior current); else order=(current prior); fi
    for v in "${order[@]}"; do taskset -c "$cpu" "./drain-$v" 3000; done
done
```

For the alignment trials add `-falign-functions=16 -falign-loops=16` or the corresponding 64-byte flags to both sync builds. The CPU frequency governors were `ondemand` on Pi 4 and `powersave` on the 3700X. CPU frequency was allowed to vary.
