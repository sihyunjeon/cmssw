#!/bin/bash
# Runs Phase2ITUnpackBench.sh on each GPU with only that GPU visible, after the benchmark's CPU flows on their own. After
# its checks it goes on in the background under nohup, so the session can be closed. After cmsenv:
#   ./Phase2ITUnpackBenchGPUs.sh              the CPU flows, the L4, then the L40, in benchgpus_<date>/ here: a directory
#                                             per round and GPU, and benchgpus.log with the summary at the end
#   ./Phase2ITUnpackBenchGPUs.sh L40          GPUs by their nvidia-smi name without "NVIDIA "
#   RUNS=20 ./Phase2ITUnpackBenchGPUs.sh      20 rounds one after another, each on one .root file of INDIR picked at
#                                             random, no file twice; the summary gives the mean and spread over rounds
#   PARALLEL=1 ./Phase2ITUnpackBenchGPUs.sh   the GPUs of a round at the same time; the CPU flows still run alone first
#   STREAMS="1 8" ./Phase2ITUnpackBenchGPUs.sh  streams on the GPU, default 1; the CPU flows keep one per thread
#   EVENTS=5000 ./Phase2ITUnpackBenchGPUs.sh  events per measurement; the benchmark's other options (FLOW, THREADS,
#                                             BLOCK, REPEATS, SOURCE, ...) come from the environment as usual
#   INDIR=/path ./Phase2ITUnpackBenchGPUs.sh  input: the .root files in that directory, default the 20_1_0_pre4 TTbar
#                                             skim in /nfs/cms/tracktrigger/sjeon_1; without RUNS the benchmark packs
#                                             the first PACK events (100) of them; IN=file:/path/a.root for every round
# A GPU in use when its turn comes (GPU-Util above 5%, more than 500 MiB used, or a process on it) is left out.
set -u
[ -n "${CMSSW_BASE:-}" ] || { echo "run cmsenv first"; exit 1; }
BENCH=$CMSSW_BASE/src/EventFilter/Phase2PixelRawToDigi/test/Phase2ITUnpackBench.sh
[ -x "$BENCH" ] || { echo "no $BENCH: pull the branch"; exit 1; }
command -v nvidia-smi > /dev/null || { echo "nvidia-smi not found"; exit 1; }
case ${RUNS-1} in '' | *[!0-9]* | 0) echo "RUNS must be a positive number"; exit 1 ;; esac
case ${PARALLEL:-0} in 0 | 1) ;; *) echo "PARALLEL must be 0 or 1"; exit 1 ;; esac
NAMES=${*:-L4 L40}
declare -A UUID
for n in $NAMES; do
  u=$(nvidia-smi --query-gpu=name,uuid --format=csv,noheader | awk -F', ' -v m="NVIDIA $n" '$1 == m {print $2}')
  [ "$(echo "$u" | grep -c .)" = 1 ] || { echo "need one GPU named NVIDIA $n, found ${u:-none}"; exit 1; }
  UUID[$n]=$u
done
CPUFLOWS=
GPUFLOWS=
for f in ${FLOW:-input gpu cpu alpaka-cpu}; do
  case $f in cpu | alpaka-cpu) CPUFLOWS="$CPUFLOWS $f" ;; *) GPUFLOWS="$GPUFLOWS $f" ;; esac
done

if [ -z "${BENCHGPUS_DIR:-}" ]; then
  # one input per line of rounds.txt; '-' is the benchmark's own
  INDIR=${INDIR-/nfs/cms/tracktrigger/sjeon_1/skimmed_GEN-SIM-DIGI-RAW/CMSSW_20_1_0_pre4/RelValTTbar_14TeV/GEN-SIM-DIGI-RAW/PU_200X_mcRun4_realistic_v1_SpecialRV311_Run4D112_RAW-v1}
  if [ -n "${IN:-}" ]; then
    inputs=$(yes "$IN" | head -n ${RUNS:-1})
  elif [ -n "$INDIR" ]; then
    [ -d "$INDIR" ] || { echo "no directory $INDIR"; exit 1; }
    files=$(ls "$INDIR"/*.root 2> /dev/null | sort | sed 's|^|file:|')
    [ -n "$files" ] || { echo "no .root files in $INDIR"; exit 1; }
    nf=$(echo "$files" | wc -l)
    if [ -n "${RUNS:-}" ]; then
      [ "$RUNS" -le "$nf" ] || { echo "RUNS=$RUNS, but there are only $nf files in $INDIR"; exit 1; }
      inputs=$(echo "$files" | shuf -n $RUNS)
      echo "input: $RUNS of the $nf files in $INDIR, picked at random"
    else
      inputs=$(echo "$files" | paste -sd, -)
      echo "input: $nf files in $INDIR"
    fi
  else
    voms-proxy-info -exists -valid 2:00 > /dev/null 2>&1 ||
      { echo "the input is read over xrootd and the proxy has under 2 hours left: voms-proxy-init --voms cms"; exit 1; }
    inputs=$(yes - | head -n ${RUNS:-1})
  fi
  # checks the benchmark's options and gets patatrack-scripts once, so that jobs at the same time don't check it out
  "$BENCH" clone || exit 1
  export PATATRACK=${PATATRACK:-$CMSSW_BASE/patatrack-scripts}
  export BENCHGPUS_DIR=$PWD/benchgpus_$(date +%Y%m%d_%H%M%S)
  mkdir -p "$BENCHGPUS_DIR" && echo "$inputs" > "$BENCHGPUS_DIR/rounds.txt" || exit 1
  nohup bash "$0" "$@" > "$BENCHGPUS_DIR/benchgpus.log" 2>&1 < /dev/null &
  echo "running in the background as process $!, so you can log out"
  echo "follow it with: tail -f $BENCHGPUS_DIR/benchgpus.log"
  exit 0
fi
cd "$BENCHGPUS_DIR" || exit 1
export STREAMS=${STREAMS:-1}
mapfile -t INPUTS < rounds.txt
R=${#INPUTS[@]}

gpu_run() {
  local n=$1 d=$2 in=$3 u=${UUID[$1]} util mem procs
  IFS=', ' read -r util mem <<< "$(nvidia-smi -i $u --query-gpu=utilization.gpu,memory.used --format=csv,noheader,nounits)"
  procs=$(nvidia-smi -i $u --query-compute-apps=pid --format=csv,noheader | grep -c .)
  mkdir -p $d
  if [ "${util:-0}" -gt 5 ] 2> /dev/null || [ "${mem:-0}" -gt 500 ] 2> /dev/null || [ "$procs" -gt 0 ]; then
    echo "### $d: $n ($u) in use: $util% GPU-Util, $mem MiB, $procs processes; not run, $(date)" | tee $d/bench.out
    return
  fi
  echo "### $d: $n ($u), streams $STREAMS, $(date)" | tee $d/bench.out
  (cd $d && CUDA_VISIBLE_DEVICES=$u cudaComputeCapabilities >> bench.out 2>&1
    CUDA_VISIBLE_DEVICES=$u IN=$in FLOW="$GPUFLOWS" "$BENCH" ${EVENTS:-} >> bench.out 2>&1
    echo "### $d: exit $?, $(date)" | tee -a bench.out)
}

for ((r = 1; r <= R; r++)); do
  d=$(printf r%02d $r)
  in=${INPUTS[r - 1]}
  [ "$in" = - ] && in=
  echo "### $d: round $r of $R on ${in:-the default input of the benchmark}, $(date)"
  if [ -n "$CPUFLOWS" ]; then
    mkdir -p $d/cpu
    (cd $d/cpu && IN=$in FLOW="$CPUFLOWS" "$BENCH" ${EVENTS:-} > bench.out 2>&1
      echo "### $d/cpu: exit $?, $(date)" | tee -a bench.out)
  fi
  [ -n "$GPUFLOWS" ] || continue
  for n in $NAMES; do
    if [ "${PARALLEL:-0}" = 1 ]; then
      gpu_run $n $d/$n "$in" &
    else
      gpu_run $n $d/$n "$in"
    fi
  done
  wait
done

python3 - "$R" "${PARALLEL:-0}" $NAMES << 'EOF'
import csv, os, re, statistics, sys

rounds, parallel, names = int(sys.argv[1]), sys.argv[2] == '1', sys.argv[3:]
inputs = [line.strip() for line in open('rounds.txt')]
order, flows = names + ['cpu'], ['input', 'gpu', 'cpu', 'alpaka-cpu']
vals, seen, notes, missing, head, raw = {}, set(), [], [], None, None
for r in range(1, rounds + 1):
    for dev in order:
        path = 'r%02d/%s/bench.out' % (r, dev)
        if not os.path.exists(path):
            continue
        intable = False
        for line in open(path):
            if line.startswith('IT unpacker benchmark:'):
                intable, head = True, head or line.strip()
            elif intable and line.startswith('  raw data:'):
                raw = raw or line.strip()
            elif intable and line.startswith('logs:'):
                intable = False
            elif intable:
                f = re.split(r'\s{2,}', line.strip())
                if len(f) < 5 or f[0] not in flows:
                    continue
                extra = [x for x in f[5:] if not re.fullmatch(r'[0-9.]+x', x)]
                if extra:
                    notes.append('r%02d/%s %s, %s: %s' % (r, dev, f[0], f[1], '; '.join(extra)))
                if f[3] == '-':
                    continue
                vals.setdefault((dev, f[0], f[1], int(f[2])), {})[r] = (float(f[3]), None if f[4] == '-' else float(f[4]))
                seen.add((r, dev))
        if (r, dev) not in seen:
            missing.append('r%02d/%s' % (r, dev))


def block(what):
    m = re.search(r'blockSize (\d+)', what)
    return int(m.group(1)) if m else 0


keys = sorted(vals, key=lambda k: (order.index(k[0]), flows.index(k[1]), k[2].split(',')[0], block(k[2]), k[3]))
cpu = [statistics.mean(v[0] for v in vals[k].values()) for k in keys if k[1] == 'cpu']
cpu = cpu[0] if cpu else None
table = []
for k in keys:
    rates = [vals[k][r][0] for r in sorted(vals[k])]
    mean = statistics.mean(rates)
    spread = statistics.stdev(rates) if len(rates) > 1 else next(iter(vals[k].values()))[1]
    vs = '%.1fx' % (mean / cpu) if cpu and k[1] in ('gpu', 'alpaka-cpu') else ''
    table.append([k[0], k[1], k[2], k[3], len(rates), '%.1f' % mean, '-' if spread is None else '%.1f' % spread,
                  '%.1f' % min(rates), '%.1f' % max(rates), vs])

with open('rounds.csv', 'w', newline='') as out:
    w = csv.writer(out)
    w.writerow(['round', 'input', 'device', 'flow', 'what', 'streams', 'ev/s', 'spread'])
    for k in keys:
        for r, (rate, spread) in sorted(vals[k].items()):
            w.writerow([r, inputs[r - 1], k[0], k[1], k[2], k[3], rate, '' if spread is None else spread])

if len(set(inputs)) == 1:
    first = inputs[0].split(',')
    src = "the benchmark's default input" if first[0] == '-' else first[0] + (
        ' (the first of %d files)' % len(first) if len(first) > 1 else '')
else:
    src = 'a different file each round, picked at random from %s (rounds.txt)' % os.path.dirname(inputs[0][5:])
get = lambda pattern: (re.search(pattern, raw or '') or [None, '?'])[1]
print()
print('IT unpacker benchmark summary: %d round%s, %s' % (rounds, 's' if rounds > 1 else '',
      head.split(': ', 1)[1] if head else 'no table found'))
print('  raw data: the first %s events of %s, gapMode %s, %s' % (get(r'raw data: (\d+) events'), src,
      get(r'gapMode (\w+)'), 'held in memory' if 'held in memory' in (raw or '') else 'read from disk'))
print('  CPU %s; GPUs %s, %s; spread: the standard deviation over the %s' % (
      get(r'; CPU ([^;]*)'), ' and '.join(names), 'at the same time' if parallel else 'one at a time',
      'rounds' if rounds > 1 else "measurements"))
head_row = ['device', 'flow', 'what', 'streams', 'rounds', 'ev/s', 'spread', 'min', 'max', 'vs cpu']
width = [max(len(str(x)) for x in col) for col in zip(head_row, *table)]
for row in [head_row] + table:
    print('  ' + '  '.join(str(x).ljust(w) for x, w in zip(row, width)).rstrip())
cols = [k for k in keys if k[1] != 'input']
if rounds > 1 and 0 < len(cols) <= 8:
    label = lambda k: k[1] if k[0] == 'cpu' else '%s b%d s%d' % (k[0], block(k[2]), k[3])
    print('  per round, ev/s:')
    rows = [['round', 'file'] + [label(k) for k in cols]]
    for r in range(1, rounds + 1):
        rows.append(['r%02d' % r, os.path.basename(inputs[r - 1].split(',')[0])[:8]] +
                    ['%.1f' % vals[k][r][0] if r in vals[k] else '-' for k in cols])
    width = [max(len(x) for x in col) for col in zip(*rows)]
    for row in rows:
        print('  ' + '  '.join(x.ljust(w) for x, w in zip(row, width)).rstrip())
for n in notes:
    print('  note: ' + n)
if missing:
    print('  no results: %s; see their bench.out' % ', '.join(missing))
print('logs: %s, every value in rounds.csv' % os.getcwd())
EOF
