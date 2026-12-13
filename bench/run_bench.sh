#!/usr/bin/env bash
# Runs the (backend x workload x threads) matrix. Median of $RUNS repeats
# per row, pinned to the core set; the spread column (max-min over median)
# reports how much noise the machine added.
set -u
B=${BENCH_BIN:-/tmp/kilo/build-bench/mempool_bench}
TAG=${TAG:-full}
RUNS=${RUNS:-5}
OPS=${OPS:-500000}
OPS_LARGE=${OPS_LARGE:-100000}
OUT=${OUT:-/tmp/kilo/bench-$TAG.csv}
PIN=${PIN:-0-$(( $(nproc) - 1 ))}

echo "backend,workload,threads,median_ms,miops,spread_pct,vmhwm_kib" > "$OUT"

for b in system pool mimalloc jemalloc; do
  for w in small64 mixed churn large; do
    for t in 1 2 4; do
      ops=$OPS
      [ "$w" = "large" ] && ops=$OPS_LARGE
      ms=(); mi=(); hm=()
      for r in $(seq "$RUNS"); do
        line=$(taskset -c "$PIN" "$B" "$b" "$w" "$t" "$ops" 2>/dev/null) || true
        IFS=, read -r _ _ _ _ m v h _ <<< "$line"
        ms+=("$m"); mi+=("$v"); hm+=("$h")
      done
      # per-metric medians: miops column is median of per-run miops
      mmed=$(printf '%s\n' "${ms[@]}"  | sort -n | awk '{a[NR]=$1} END{print a[int((NR+1)/2)]}')
      imed=$(printf '%s\n' "${mi[@]}"  | sort -n | awk '{a[NR]=$1} END{print a[int((NR+1)/2)]}')
      hmed=$(printf '%s\n' "${hm[@]}"  | sort -n | awk '{a[NR]=$1} END{print a[int((NR+1)/2)]}')
      spr=$(printf '%s\n' "${mi[@]}"   | sort -n | awk '{a[NR]=$1} END{d=(a[NR]-a[1]); printf "%.0f", (a[int((NR+1)/2)] ? d*100/a[int((NR+1)/2)] : 0)}')
      echo "$b,$w,$t,$mmed,$imed,$spr,$hmed" >> "$OUT"
    done
  done
done
column -t -s, "$OUT"
