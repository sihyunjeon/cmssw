#!/bin/bash
# Runs Phase2ITUnpackBench.sh on each GPU with only that GPU visible, after the benchmark's CPU flows on their own. After
# its checks it goes on in the background under nohup, so the session can be closed. After cmsenv:
#   ./Phase2ITUnpackBenchGPUs.sh              the CPU flows, the L4, then the L40, in benchgpus_<date>/ here: a directory
#                                             per round, number of threads and GPU, and benchgpus.log with the summary
#   ./Phase2ITUnpackBenchGPUs.sh L40          GPUs by their nvidia-smi name without "NVIDIA "
#   RUNS=20 ./Phase2ITUnpackBenchGPUs.sh      20 rounds one after another, each on one .root file of INDIR picked at
#                                             random, no file twice; the summary gives the mean and spread over rounds
#   PARALLEL=1 ./Phase2ITUnpackBenchGPUs.sh   the GPUs of a round at the same time; the CPU flows still run alone first
#   THREADS="1 8" ./Phase2ITUnpackBenchGPUs.sh  CPU threads, default 8; each round runs everything at 1, then at 8.
#                                             Below 8 threads the CPU flows take EVENTS * threads / 8 events (at least
#                                             1000), so that they take about as long as at 8
#   STREAMS="1 8" ./Phase2ITUnpackBenchGPUs.sh  streams on the GPU, default 1; the CPU flows keep one per thread
#   EVENTS=5000 ./Phase2ITUnpackBenchGPUs.sh  events per measurement, default 20000; the benchmark's other options
#                                             (FLOW, BLOCK, REPEATS, SOURCE, ...) come from the environment as usual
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
THREADS=$(echo ${THREADS:-8})
EV=${EVENTS:-20000}
for v in $THREADS $EV; do
  case $v in *[!0-9]* | 0*) echo "THREADS and EVENTS must be positive numbers, e.g. THREADS=\"1 8\""; exit 1 ;; esac
done
[ -n "$THREADS" ] || { echo "THREADS must be positive numbers, e.g. THREADS=\"1 8\""; exit 1; }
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
  # checks the benchmark's options, which take one number of threads, and gets patatrack-scripts once, so that jobs at
  # the same time don't check it out
  THREADS=${THREADS%% *} "$BENCH" clone || exit 1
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
  local n=$1 d=$2 in=$3 t=$4 u=${UUID[$1]} util mem procs
  IFS=', ' read -r util mem <<< "$(nvidia-smi -i $u --query-gpu=utilization.gpu,memory.used --format=csv,noheader,nounits)"
  procs=$(nvidia-smi -i $u --query-compute-apps=pid --format=csv,noheader | grep -c .)
  mkdir -p $d
  if [ "${util:-0}" -gt 5 ] 2> /dev/null || [ "${mem:-0}" -gt 500 ] 2> /dev/null || [ "$procs" -gt 0 ]; then
    echo "### $d: $n ($u) in use: $util% GPU-Util, $mem MiB, $procs processes; not run, $(date)" | tee $d/bench.out
    return
  fi
  echo "### $d: $n ($u), threads $t, streams $STREAMS, $(date)" | tee $d/bench.out
  (cd $d && CUDA_VISIBLE_DEVICES=$u cudaComputeCapabilities >> bench.out 2>&1
    CUDA_VISIBLE_DEVICES=$u THREADS=$t IN=$in FLOW="$GPUFLOWS" "$BENCH" $EV >> bench.out 2>&1
    echo "### $d: exit $?, $(date)" | tee -a bench.out)
}

cpu_events() {
  local e=$((EV * $1 / 8)) low=$((EV < 1000 ? EV : 1000))
  [ $e -lt $low ] && e=$low
  [ $e -gt $EV ] && e=$EV
  echo $e
}

for ((r = 1; r <= R; r++)); do
  in=${INPUTS[r - 1]}
  [ "$in" = - ] && in=
  echo "### $(printf r%02d $r): round $r of $R on ${in:-the default input of the benchmark}, $(date)"
  for t in $THREADS; do
    d=$(printf r%02d/t%d $r $t)
    if [ -n "$CPUFLOWS" ]; then
      mkdir -p $d/cpu
      (cd $d/cpu && THREADS=$t IN=$in FLOW="$CPUFLOWS" "$BENCH" $(cpu_events $t) > bench.out 2>&1
        echo "### $d/cpu: exit $?, $(date)" | tee -a bench.out)
    fi
    [ -n "$GPUFLOWS" ] || continue
    for n in $NAMES; do
      if [ "${PARALLEL:-0}" = 1 ]; then
        gpu_run $n $d/$n "$in" $t &
      else
        gpu_run $n $d/$n "$in" $t
      fi
    done
    wait
  done
done

python3 - "$R" "${PARALLEL:-0}" "$THREADS" $NAMES << 'EOF'
import csv, os, re, statistics, sys

rounds, parallel, names = int(sys.argv[1]), sys.argv[2] == '1', sys.argv[4:]
threads = [int(t) for t in sys.argv[3].split()]
inputs = [line.strip() for line in open('rounds.txt')]
order, flows = names + ['cpu'], ['input', 'gpu', 'cpu', 'alpaka-cpu']
vals, seen, notes, missing, heads, raw = {}, set(), [], [], {}, None
for r in range(1, rounds + 1):
    for t in threads:
        for dev in order:
            where = 'r%02d/t%d/%s' % (r, t, dev)
            if not os.path.exists(where + '/bench.out'):
                continue
            intable = False
            for line in open(where + '/bench.out'):
                if line.startswith('IT unpacker benchmark:'):
                    intable = True
                    heads.setdefault((t, dev == 'cpu'), line.split(': ', 1)[1].strip())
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
                        notes.append('%s %s, %s: %s' % (where, f[0], f[1], '; '.join(extra)))
                    if f[3] == '-':
                        continue
                    vals.setdefault((dev, f[0], f[1], t, int(f[2])), {})[r] = (float(f[3]),
                                                                              None if f[4] == '-' else float(f[4]))
                    seen.add(where)
            if where not in seen:
                missing.append(where)


def block(what):
    m = re.search(r'blockSize (\d+)', what)
    return int(m.group(1)) if m else 0


keys = sorted(vals, key=lambda k: (order.index(k[0]), flows.index(k[1]), k[2].split(',')[0], k[3], k[4], block(k[2])))
cpu = {k[3]: statistics.mean(v[0] for v in vals[k].values()) for k in keys if k[1] == 'cpu'}
table = []
for k in keys:
    rates = [vals[k][r][0] for r in sorted(vals[k])]
    mean = statistics.mean(rates)
    spread = statistics.stdev(rates) if len(rates) > 1 else next(iter(vals[k].values()))[1]
    vs = '%.1fx' % (mean / cpu[k[3]]) if k[3] in cpu and k[1] in ('gpu', 'alpaka-cpu') else ''
    table.append([k[0], k[1], k[2], k[3], k[4], len(rates), '%.1f' % mean, '-' if spread is None else '%.1f' % spread,
                  '%.1f' % min(rates), '%.1f' % max(rates), vs])

with open('rounds.csv', 'w', newline='') as out:
    w = csv.writer(out)
    w.writerow(['round', 'input', 'device', 'flow', 'what', 'threads', 'streams', 'ev/s', 'spread'])
    for k in keys:
        for r, (rate, spread) in sorted(vals[k].items()):
            w.writerow([r, inputs[r - 1], k[0], k[1], k[2], k[3], k[4], rate, '' if spread is None else spread])

if len(set(inputs)) == 1:
    first = inputs[0].split(',')
    src = "the benchmark's default input" if first[0] == '-' else first[0] + (
        ' (the first of %d files)' % len(first) if len(first) > 1 else '')
else:
    src = 'a different file each round, picked at random from %s (rounds.txt)' % os.path.dirname(inputs[0][5:])
get = lambda pattern: (re.search(pattern, raw or '') or [None, '?'])[1]
# the header of the GPU flows at the most threads, for all of them; the CPU flows' events where they differ
main = next((heads[k] for k in sorted(heads, key=lambda k: (k[1], -k[0]))), None)
events = lambda h: re.match(r'\d+', h).group(0)
tl = ', '.join(map(str, threads[:-1])) + ' and ' * (len(threads) > 1) + str(threads[-1])
print()
print('IT unpacker benchmark summary: %d round%s, %s' % (rounds, 's' if rounds > 1 else '',
      re.sub(r'\d+ threads', tl + (' thread' if threads == [1] else ' threads'), main) if main else 'no table found'))
for t in threads:
    h = heads.get((t, True))
    if h and main and events(h) != events(main):
        print('  cpu and alpaka-cpu at %d thread%s: %s' % (t, '' if t == 1 else 's', h.split(', %d threads' % t)[0]))
print('  raw data: the first %s events of %s, gapMode %s, %s' % (get(r'raw data: (\d+) events'), src,
      get(r'gapMode (\w+)'), 'held in memory' if 'held in memory' in (raw or '') else 'read from disk'))
print('  CPU %s; GPUs %s, %s; spread: the standard deviation over the %s; vs cpu: against the cpu flow with as many'
      ' threads' % (get(r'; CPU ([^;]*)'), ' and '.join(names), 'at the same time' if parallel else 'one at a time',
                    'rounds' if rounds > 1 else "measurements"))
head_row = ['device', 'flow', 'what', 'threads', 'streams', 'rounds', 'ev/s', 'spread', 'min', 'max', 'vs cpu']
width = [max(len(str(x)) for x in col) for col in zip(head_row, *table)]
for row in [head_row] + table:
    print('  ' + '  '.join(str(x).ljust(w) for x, w in zip(row, width)).rstrip())
# the gpu flow's block sizes side by side, each against the best of its row in the same rounds
mode = lambda k: k[2].split(',')[0]
mean = lambda k: statistics.mean(v[0] for v in vals[k].values())
gpu = [k for k in keys if k[1] == 'gpu']
blocks, modes = sorted({block(k[2]) for k in gpu}), sorted({mode(k) for k in gpu})
at = {(k[0], mode(k), k[3], k[4], block(k[2])): k for k in gpu}
best = {}
for k in gpu:
    g = (k[0], mode(k), k[3], k[4])
    if g not in best or mean(k) > mean(best[g]):
        best[g] = k
if len(blocks) > 1:
    print("  block sizes, gpu flow: ev/s, and in brackets the change against the best of the row in %, the mean over"
          " the rounds of each round's own ratio +- its standard error")
    rows = [['device'] + ['decode'] * (len(modes) > 1) + ['threads', 'streams'] + ['b%d' % b for b in blocks] + ['best']]
    for g in sorted(best, key=lambda g: (order.index(g[0]), g[1], g[2], g[3])):
        row = [g[0]] + [g[1]] * (len(modes) > 1) + [str(g[2]), str(g[3])]
        for b in blocks:
            k = at.get(g + (b,))
            common = sorted(set(vals[k]) & set(vals[best[g]])) if k and k != best[g] else []
            d = [100 * (vals[k][r][0] / vals[best[g]][r][0] - 1) for r in common]
            if k is None:
                row.append('-')
            elif not d:
                row.append('%.0f' % mean(k))
            else:
                se = '+-%.1f' % (statistics.stdev(d) / len(d) ** 0.5) if len(d) > 1 else ''
                row.append('%.0f (%+.1f%s)' % (mean(k), statistics.mean(d), se))
        rows.append(row + ['b%d' % block(best[g][2])])
    width = [max(len(x) for x in col) for col in zip(*rows)]
    for row in rows:
        print('  ' + '  '.join(x.ljust(w) for x, w in zip(row, width)).rstrip())
cols = [k for k in keys if k[1] != 'input' and (k[1] != 'gpu' or k == best[(k[0], mode(k), k[3], k[4])])]
if rounds > 1 and 0 < len(cols) <= 16:
    label = lambda k: '%s t%d' % (k[1], k[3]) if k[0] == 'cpu' else '%s b%d t%d s%d' % (k[0], block(k[2]), k[3], k[4])
    print('  per round, ev/s%s:' % (', the gpu flow at the best block size of each row above' if len(blocks) > 1 else ''))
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
