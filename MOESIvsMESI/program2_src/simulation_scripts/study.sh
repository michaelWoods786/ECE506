#!/bin/bash
#SBATCH -J study
#SBATCH -o study.log
#SBATCH -t 04:00:00

# Runs MESI (6), MOESI (4), MESIF (11) on every trace in traces/,
# at the baseline (8 KB, 8-way, 64 B) plus a cache-size and block-size sweep.
# All counters are summed over the 16 caches.
#
# Submit from <project>/simulation_scripts:   cd simulation_scripts && sbatch study.sh
# Output (all in simulation_scripts/results/):
#   summary.csv   every run, every counter
#   a/a.csv       (a) MESI vs MESIF, baseline: where MESIF helps
#   b/b.csv       (b) MESI vs MESIF, baseline: where it is a wash
#   c/c.csv       (c) cache-size and block-size sweeps, all protocols
#   d/d.csv       (d) MOESI vs MESIF, baseline: F vs O
#   raw/          full simulator output of every run
#   profile/      block_profile report per trace and block size (32, 64, 128 B)
#   profile/profile_summary.csv   sharing categories + write handoffs, one CSV

ASSOC=8
NPROC=16
BASE_CACHE=8192
BASE_BLOCK=64
CONFIGS="4096:64 8192:64 16384:64 32768:64 65536:64 8192:32 8192:128"

# Layout:  <project>/Makefile, *.cc, traces/        <- simulator + traces
#          <project>/simulation_scripts/study.sh    <- this script (submit from here)
#          <project>/simulation_scripts/results/    <- output
SCRIPTS="${SLURM_SUBMIT_DIR:-$PWD}"
if [ -f "$SCRIPTS/Makefile" ]; then PROJECT="$SCRIPTS"; else PROJECT="$(dirname "$SCRIPTS")"; fi
SIM="$PROJECT/simulate_cache"
echo "Project: $PROJECT"
echo "Results: $SCRIPTS/results"

if grep -q $'\r' "$0" 2>/dev/null; then
  echo "ERROR: this script has Windows line endings. Run:  sed -i 's/\r\$//' study.sh   then resubmit."; exit 1
fi
[ -f "$PROJECT/Makefile" ] || { echo "ERROR: no Makefile in $PROJECT - submit from <project>/simulation_scripts"; exit 1; }
( cd "$PROJECT" && make clean && make ) || { echo "BUILD FAILED"; exit 1; }
[ -x "$SIM" ] || { echo "ERROR: $SIM was not built"; exit 1; }
ls "$PROJECT"/traces/* > /dev/null 2>&1 || { echo "ERROR: no files in $PROJECT/traces/"; exit 1; }

cd "$SCRIPTS"
# Reuse finished runs unless FORCE=1:   FORCE=1 sbatch study.sh   (redo everything)
# Use FORCE=1 after changing the simulator code, or the old outputs will be reused.
FORCE="${FORCE:-0}"
if [ "$FORCE" = "1" ]; then
  echo "FORCE=1: deleting old results and recomputing everything"
  rm -rf results
fi
mkdir -p results/raw results/a results/b results/c results/d

S=results/summary.csv
echo "trace,protocol,cache_bytes,block_bytes,memory_transactions,memory_reads,memory_writes,cache2cache,invalidations,interventions,flushes,writebacks,M2S,M2O,miss_rate,reads,writes,read_misses,write_misses,bus_rds,bus_rdxs,bus_upgrs" > $S

for t in "$PROJECT"/traces/*; do
  name=$(basename "$t")
  for cfg in $CONFIGS; do
    cache=${cfg%%:*}
    block=${cfg##*:}
    for p in MESI:6 MOESI:4 MESIF:11; do
      proto=${p%%:*}
      num=${p##*:}
      out=results/raw/${name}_${proto}_c${cache}_b${block}.txt
      if grep -q "Simulation results (Cache $((NPROC - 1)))" "$out" 2>/dev/null; then
        echo "reused: $name $proto cache=$cache block=$block"
      else
        "$SIM" smp $cache $ASSOC $block $NPROC $num "$t" > "$out" 2>&1
      fi
      if ! grep -q "Simulation results (Cache $((NPROC - 1)))" "$out"; then
        echo "ERROR: run failed: $SIM smp $cache $ASSOC $block $NPROC $num $t"
        echo "---- its output ----"; tail -n 20 "$out"
        exit 1
      fi
      awk -v tr="$name" -v pr="$proto" -v c="$cache" -v b="$block" '
        /number of reads:/                 {r   += $NF}
        /number of read misses:/           {rm  += $NF}
        /number of writes:/                {w   += $NF}
        /number of write misses:/          {wm  += $NF}
        /number of writebacks:/            {wb  += $NF}
        /number of M2S transitions:/       {m2s += $NF}
        /number of M2O transitions:/       {m2o += $NF}
        /number of memory transactions:/   {mem += $NF}
        /number of cache-to-cache/         {c2c += $NF}
        /number of interventions:/         {itv += $NF}
        /number of invalidations:/         {inv += $NF}
        /number of flushes:/               {fl  += $NF}
        /number of BusRds issued:/         {brd += $NF}
        /number of BusRdXs issued:/        {brx += $NF}
        /number of BusUpgrs issued:/       {bup += $NF}
        END {
          memrd = mem - wb                              # blocks supplied by memory
          memwr = wb + (pr == "MOESI" ? 0 : m2s)        # Section 5(d) definition
          printf "%s,%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.6f,%d,%d,%d,%d,%d,%d,%d\n",
            tr, pr, c, b, mem, memrd, memwr, c2c, inv, itv, fl, wb, m2s, m2o,
            (r + w) ? (rm + wm) / (r + w) : 0, r, w, rm, wm, brd, brx, bup
        }' "$out" >> $S
      echo "done: $name $proto cache=$cache block=$block"
    done
  done
done

# ---- Split summary.csv into one file per part ----
# pick COLUMNS (comma list) from rows matching the filter
pick() {   # pick <filter: base|sweep> <protocols regex> <columns> <outfile>
  awk -F, -v mode="$1" -v protos="$2" -v cols="$3" -v bc=$BASE_CACHE -v bb=$BASE_BLOCK '
    NR == 1 { for (i = 1; i <= NF; i++) idx[$i] = i; n = split(cols, want, ",");
              for (j = 1; j <= n; j++) printf "%s%s", want[j], (j < n ? "," : "\n"); next }
    $idx["protocol"] !~ "^(" protos ")$" { next }
    mode == "base"  && !($idx["cache_bytes"] == bc && $idx["block_bytes"] == bb) { next }
    mode == "sweep" && !($idx["cache_bytes"] == bc || $idx["block_bytes"] == bb) { next }
    { for (j = 1; j <= n; j++) printf "%s%s", $idx[want[j]], (j < n ? "," : "\n") }
  ' $S > "$4"
}

pick base  "MESI|MESIF" \
  "trace,protocol,cache2cache,memory_reads,memory_transactions,reads,writes,bus_rds" results/a/a.csv
pick base  "MESI|MESIF" \
  "trace,protocol,invalidations,interventions,flushes,writebacks,M2S,miss_rate,cache2cache,memory_reads,reads,writes,bus_rdxs,bus_upgrs" results/b/b.csv
pick sweep "MESI|MOESI|MESIF" \
  "trace,protocol,cache_bytes,block_bytes,memory_reads,memory_writes,cache2cache,invalidations,flushes,miss_rate" results/c/c.csv
pick base  "MOESI|MESIF" \
  "trace,protocol,memory_writes,writebacks,M2S,M2O,flushes,cache2cache,memory_reads,memory_transactions,invalidations,interventions,miss_rate" results/d/d.csv

# ---- Per-block sharing profile of each trace (block_profile, built by make) ----
PROF="$PROJECT/block_profile"
PROFILE_SIZES="32 64 128"
if [ -x "$PROF" ]; then
  mkdir -p results/profile
  PS=results/profile/profile_summary.csv
  echo "trace,block_bytes,category,blocks,pct_blocks,pct_accesses,pct_writes" > $PS
  for t in "$PROJECT"/traces/*; do
    name=$(basename "$t")
    for b in $PROFILE_SIZES; do
      out=results/profile/${name}_b${b}.txt
      if grep -q "total handoffs:" "$out" 2>/dev/null; then
        echo "reused profile: $name block=$b"
      else
        "$PROF" "$t" $b > "$out" 2>/dev/null || { echo "ERROR: block_profile failed on $name b=$b"; continue; }
      fi
      # pull the category rows and the handoff line into one CSV
      awk -v tr="$name" -v b="$b" '
        /^Sharing categories/ { incat = 1; getline; next }
        incat && NF == 0      { incat = 0 }
        incat {
          wr = $NF; acc = $(NF-1); blk = $(NF-2); nb = $(NF-3)
          gsub("%", "", wr); gsub("%", "", acc); gsub("%", "", blk)
          cat = $1; for (i = 2; i <= NF - 4; i++) cat = cat " " $i
          printf "%s,%s,\"%s\",%s,%s,%s,%s\n", tr, b, cat, nb, blk, acc, wr
        }
        /blocks with at least one handoff:/ {
          n = $(NF-3); p = $(NF-2); gsub("[(%]", "", p)
          printf "%s,%s,\"blocks with a write handoff\",%s,%s,,\n", tr, b, n, p
        }
        /total handoffs:/ { printf "%s,%s,\"total write handoffs\",%s,,,\n", tr, b, $NF }
      ' "$out" >> $PS
      echo "profiled: $name block=$b"
    done
  done
else
  echo "WARNING: $PROF not found - skipping the block profile (is block_profile.c in the project and in the Makefile?)"
fi

echo
echo "== Done =="
for f in results/summary.csv results/a/a.csv results/b/b.csv results/c/c.csv results/d/d.csv results/profile/profile_summary.csv; do
  [ -f "$f" ] && echo "$f  ($(($(wc -l < $f) - 1)) rows)"
done
