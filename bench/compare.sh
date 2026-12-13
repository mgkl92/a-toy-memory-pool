#!/usr/bin/env bash
# App-shaped cross-allocator comparison. Each row: best of $RUNS, one process
# per config (RSS isolation). Fields: backend,workload,threads,ops,wallMs,
# mops,hwm_kib,nulls.
#
# REGIME=retain (default) equalizes page RETURN policy so the table measures
# allocator behavior, not madvise heuristics: mimalloc's default purge delay
# (~10ms) fires constantly inside tight sub-second benchmark loops and costs
# it ~4x on mid-size classes, while jemalloc (10s decay) and glibc (arena
# retention) never return pages within a run. Proven, not folklore:
# MIMALLOC_PURGE_DELAY=1000 restores mimalloc on json-dom from 4.8 to 21
# Mops/s. REGIME=default runs every backend with its stock policy instead.
# Our pool keeps its compile-time MAX_FREE_BYTES = 8 MiB ceiling by design.
set -u
B=${BENCH_BIN:-/tmp/kilo/build-bench/mempool_bench}
RUNS=${RUNS:-3}
PIN=${PIN:-0-$(( $(nproc) - 1 ))}
BACKENDS=${BACKENDS:-"system mimalloc jemalloc pool"}
WORKLOADS=${WORKLOADS:-"json-dom ecs web lru-cache particle"}
OPS=${OPS:-500000}

printf '%-10s %-11s %3s %10s %10s\n' backend workload thr mops hwm_kib
REGIME=${REGIME:-retain}

env_for() {  # page-return-policy equalizer per backend
  case "$1:$REGIME" in
    mimalloc:retain) echo "MIMALLOC_PURGE_DELAY=100000" ;;
    jemalloc:retain) echo "MALLOC_CONF=dirty_decay_ms:-1,muzzy_decay_ms:-1" ;;
    *) echo "" ;;
  esac
}

for w in $WORKLOADS; do
  for t in 1 4; do
    for b in $BACKENDS; do
      best=""; besthwm=""
      for r in $(seq "$RUNS"); do
        line=$(taskset -c "$PIN" env $(env_for "$b") "$B" "$b" "$w" "$t" "$OPS" 2>/dev/null)
        m=$(echo "$line" | cut -d, -f6)
        h=$(echo "$line" | cut -d, -f7)
        if [ -z "$best" ] || awk "BEGIN{exit !($m>$best)}"; then best=$m; besthwm=$h; fi
      done
      printf '%-10s %-11s %3s %10s %10s\n' "$b" "$w" "$t" "$best" "$besthwm"
    done
  done
done
