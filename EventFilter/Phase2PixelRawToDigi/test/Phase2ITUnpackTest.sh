#!/bin/bash
# Checks the Alpaka IT unpacker (Phase2ITRawToPixelProducer) on a GPU, in three parts:
#   digis     the round trip digis -> packer -> unpackers in every packing mode, and deliberately damaged raw data. The
#             GPU's digis are compared to the packed ones (not for damaged data), to those of the CPU unpacker,
#             RawToPixelProducer, and in all columns and rows to those of the serial backend.
#   settings  the same comparison for what can go wrong on a GPU only: other block sizes, 1 to 32 events at a time, 8
#             unpackers on each event, no asynchronous work, GPU memory overwritten when it is allocated and freed, each
#             GPU alone, several files, and made-up digis, from empty events to full modules and every possible hitmap
#   timing    the time per event of both unpackers, one event at a time, the GPU synchronised so that its kernels are
#             included
# After cmsenv:
#   ./Phase2ITUnpackTest.sh                   all parts, 100 events (20 for the damaged data and most settings)
#   ./Phase2ITUnpackTest.sh 20                fewer events
#   PART="digis settings" ./Phase2ITUnpackTest.sh   some parts only
#   JOBS=2 ./Phase2ITUnpackTest.sh            jobs at a time in the first two parts, default one per 8 cores, up to 4
#   FILES=20 ./Phase2ITUnpackTest.sh          files of INDIR for the check with several files, default 5
#   BLOCK="64 128" ./Phase2ITUnpackTest.sh    the block sizes to time, default 32 64 128 256
#   CUDA_VISIBLE_DEVICES=1 ./Phase2ITUnpackTest.sh   one GPU; otherwise the timing uses the first, the rest all of them
#   GPU=gpu-amd ./Phase2ITUnpackTest.sh       an AMD GPU
#   IN=file:/path/a.root ./Phase2ITUnpackTest.sh   the input, default the first file of the 20_1_0_pre4 TTbar skim in
#                                             INDIR, or without that directory the cfg's RelVal file over xrootd
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
N=${1:-100}
PARTS=${PART:-digis settings timing}
JOBS=${JOBS:-$(($(nproc) / 8))}
FILES=${FILES:-5}
BLOCKS=${BLOCK:-32 64 128 256}
GPU=${GPU:-gpu-nvidia}
INDIR=${INDIR-/nfs/cms/tracktrigger/sjeon_1/skimmed_GEN-SIM-DIGI-RAW/CMSSW_20_1_0_pre4/RelValTTbar_14TeV/GEN-SIM-DIGI-RAW/PU_200X_mcRun4_realistic_v1_SpecialRV311_Run4D112_RAW-v1}

case $N in '' | *[!0-9]* | 0) echo "usage: $0 [events]"; exit 1 ;; esac
case $JOBS$FILES in *[!0-9]*) echo "JOBS and FILES must be numbers"; exit 1 ;; esac
JOBS=$((JOBS < 1 ? 1 : JOBS > 4 ? 4 : JOBS))
case $BLOCKS in *[!0-9\ ]*) echo "BLOCK must be block sizes separated by spaces, e.g. BLOCK=\"64 128\""; exit 1 ;; esac
for p in $PARTS; do
  case $p in digis | settings | timing) ;; *) echo "PART must be digis, settings or timing"; exit 1 ;; esac
done
case $GPU in
  gpu-nvidia) TOOL=cuda ;;
  gpu-amd) TOOL=rocm ;;
  *) echo "GPU must be gpu-nvidia or gpu-amd"; exit 1 ;;
esac
command -v cmsRun > /dev/null || { echo "cmsRun not found: run cmsenv first"; exit 1; }
${TOOL}IsEnabled > /dev/null 2>&1 || { echo "CMSSW can't use a GPU here (${TOOL}IsEnabled)"; exit 1; }
# the visible GPUs in the order the jobs number them
mapfile -t GPUS < <(${TOOL}ComputeCapabilities 2> /dev/null | sed -E 's/^ *[0-9]+ +[^ ]+ +//')
IFS=, read -ra NUMBERS <<< "${CUDA_VISIBLE_DEVICES:-$(seq -s, 0 $((${#GPUS[@]} - 1)))}"

IN=${IN:-}
MANY=$IN
if [ -z "$IN" ] && [ -n "$INDIR" ]; then
  MANY=$(ls "$INDIR"/*.root 2> /dev/null | head -$FILES | sed 's|^|file:|' | paste -sd,)
  IN=${MANY%%,*}
fi
if [ -z "$IN" ]; then
  voms-proxy-info -exists > /dev/null 2>&1 ||
    { echo "the default input is read over xrootd: run voms-proxy-init --voms cms first"; exit 1; }
fi

OUT=$PWD/unpacktest_$(date +%Y%m%d_%H%M%S)
mkdir -p "$OUT" || exit 1
trap 'kill $(jobs -p) 2> /dev/null; exit 1' INT TERM

# the checks: what to call them, their environment and the options of PixelDigiToRawAlpakaCheck_cfg.py
names=() envs=() options=()
add() {
  names+=("$1") envs+=("$2")
  case $3 in *pattern=* | *inputFiles=*) options+=("$3") ;; *) options+=("$3${IN:+ inputFiles=$IN}") ;; esac
}
few=$((N < 20 ? N : 20))
for p in $PARTS; do
  if [ $p = digis ]; then
    for gap in DROP KEEP AGGREGATE; do
      add "$gap" "" "threads=8 maxEvents=$N gapMode=$gap"
    done
    for gap in DROP KEEP; do
      add "$gap, no ToT" "" "threads=8 maxEvents=$N gapMode=$gap dropTot=1"
      add "$gap, damaged" "" "threads=8 maxEvents=$few gapMode=$gap damage=all"
    done
  elif [ $p = settings ]; then
    keep="gapMode=KEEP maxEvents=$few"
    for b in 1 32 64 100 256 1024; do
      add "KEEP, block size $b" "" "threads=8 $keep blockSize=$b"
    done
    add "KEEP, 1 event at a time" "" "threads=1 $keep"
    add "KEEP, 32 events at a time" "" "threads=32 maxEvents=$N gapMode=KEEP"
    add "KEEP, 8 unpackers at a time" "" "threads=16 $keep copies=8"
    add "KEEP, nothing asynchronous" "" "threads=1 $keep syncForTiming=1"
    junk=MALLOC_CONF=junk:true  # the same for the memory of the CPU backend
    add "KEEP, memory overwritten" $junk "threads=8 $keep fill=1"
    add "DROP, no ToT, memory overwritten" $junk "threads=8 maxEvents=$few gapMode=DROP dropTot=1 fill=1"
    add "KEEP, damaged, memory overwritten" $junk "threads=8 $keep damage=all fill=1"
    if [ $GPU = gpu-nvidia ] && [ ${#NUMBERS[@]} -gt 1 ]; then
      for i in ${!NUMBERS[@]}; do
        add "KEEP, only ${GPUS[i]:-GPU ${NUMBERS[i]}}" CUDA_VISIBLE_DEVICES=${NUMBERS[i]} "threads=8 $keep"
      done
    fi
    [ -n "$MANY" ] && add "KEEP, all events of $(tr , '\n' <<< "$MANY" | wc -l) file(s)" "" \
      "threads=16 gapMode=KEEP maxEvents=-1 inputFiles=$MANY"
    made="pattern=1 threads=8 maxEvents=50"
    for gap in DROP KEEP AGGREGATE; do
      add "made-up, $gap" "" "$made gapMode=$gap"
    done
    add "made-up, DROP, no ToT" "" "$made gapMode=DROP dropTot=1"
    add "made-up, KEEP, no ToT" "" "$made gapMode=KEEP dropTot=1"
    add "made-up, KEEP, damaged" "" "$made gapMode=KEEP damage=all"
    add "made-up, KEEP, block size 1" "" "$made gapMode=KEEP blockSize=1"
    add "made-up, KEEP, block size 1024" "" "$made gapMode=KEEP blockSize=1024"
    add "made-up, KEEP, 8 at a time, memory overwritten" $junk \
      "pattern=1 threads=16 maxEvents=20 gapMode=KEEP copies=8 fill=1"
  fi
done

check() {
  local i=$1 code
  (cd "$OUT" && env ${envs[i]} timeout $((900 + 30 * FILES)) cmsRun "$HERE/PixelDigiToRawAlpakaCheck_cfg.py" accelerator=$GPU \
    ${options[i]} > "check$i.log" 2>&1)
  code=$?
  echo "$i|$code|${names[i]}" >> "$OUT/checks.txt"
  echo "[$(wc -l < "$OUT/checks.txt")/${#names[@]}] ${names[i]}: $([ $code = 0 ] && echo done || echo "exit $code")"
}
[ ${#names[@]} -gt 0 ] && echo "=== ${#names[@]} checks, $JOBS at a time; logs in $OUT"
for i in ${!names[@]}; do
  while [ $(jobs -rp | wc -l) -ge $JOBS ]; do wait -n; done
  check $i &
done
wait

run() {
  local name=$1
  shift
  echo "=== $name: $*"
  (cd "$OUT" && cmsRun "$HERE/PixelDigiToRawAlpakaProducer_cfg.py" "$@" maxEvents=$N gapMode=KEEP timing=1 \
    ${IN:+inputFiles=$IN} > "$name.log" 2>&1)
  echo "$name $?" >> "$OUT/timing.txt"
}
if [[ " $PARTS " = *" timing "* ]]; then
  run timing_cpu accelerator=cpu
  for b in $BLOCKS; do
    run timing_gpu_b$b accelerator=$GPU syncForTiming=1 blockSize=$b
  done
fi

python3 - "$OUT" "$(IFS=,; echo "${GPUS[*]}")" "${IN:-the RelVal file of the cfg}" << 'EOP'
import os
import re
import sys

out, gpus, src = sys.argv[1:]
CPU, ALPAKA = 'RawToPixelProducer', 'Phase2ITRawToPixelProducer'
failed = 0


def lines(name):
    return open(out + '/' + name).read().splitlines() if os.path.exists(out + '/' + name) else []


def failure(log, code):
    """Why a job stopped: the time limit or its first exception"""
    if code == '124':
        return 'not done within the time limit'
    found = re.search(r"An exception of category '(\w+)'.*?Exception Message:\n(.*?)\n", log, re.S)
    return ('exit %s%s' % (code, ', %s: %s' % found.groups() if found else ''))[:110]


def warnings(log):
    """The malformed-data warning of each unpacker, by event"""
    seen = {}
    message = r'^%MSG-w \S+:\s+\S+:(\w+) [^\n]* Event: (\d+)\n(.*?)\n%MSG'
    for label, event, text in re.findall(message, log, re.M | re.S):
        seen.setdefault(label, {})[event] = text
    return seen


checks, timing = [], []
for line in sorted(lines('checks.txt'), key=lambda line: int(line.split('|')[0])):
    number, code, name = line.split('|')
    log = open('%s/check%s.log' % (out, number), errors='replace').read()
    # one line per unpacker
    totals = [list(map(int, t)) for t in re.findall(
        r'TOTAL: events (\d+), digis (\d+) packed, (\d+) cpu and (\d+) alpaka, not as packed (\d+) cpu and (\d+) alpaka, '
        r'alpaka not as cpu (\d+), rows not as serial (\d+)', log)]
    wrong = [sum(t[i] for t in totals) for i in range(4, 8)]
    if not totals or totals[0][0] == 0 or (code != '0' and not any(wrong)):
        checks.append([name, 'FAILED'] + [''] * 6 + [failure(log, code)])
        failed += 1
        continue
    same = not any(wrong)
    note = ''
    if 'damaged' in name:
        seen = warnings(log)
        alike = len(seen) == 3 and len({tuple(sorted(w.items())) for w in seen.values()}) == 1
        note = 'same warnings' if alike else 'WARNINGS DIFFER'
        same = same and alike
        wrong[:2] = '-', '-'
    cpuPacked, gpuPacked, gpuCpu, gpuSerial = map(str, wrong)
    checks.append([name, 'same' if same else 'DIFFERENT', str(totals[0][0]), str(totals[0][3]), gpuPacked, gpuCpu,
                   cpuPacked, gpuSerial, note])
    failed += not same
for line in lines('timing.txt'):
    name, code = line.split()
    log = open('%s/%s.log' % (out, name), errors='replace').read()
    report = re.findall(r'^TimeReport\s+([\d.]+)\s+[\d.]+\s+(\w+)\s*$', log, re.M)
    ms = {module: 1e3 * float(seconds) for seconds, module in report}
    if code != '0' or ALPAKA not in ms:
        timing.append([ALPAKA, name[7:], 'FAILED, ' + failure(log, code)])
        failed += 1
    elif name == 'timing_cpu':
        timing += [[CPU, 'CPU', '%.2f' % ms[CPU]], [ALPAKA, 'CPU (serial backend)', '%.2f' % ms[ALPAKA]]]
    else:
        timing.append([ALPAKA, '%s, blockSize %s' % (gpus.split(',')[0] or 'GPU', name.split('_b')[1]),
                       '%.2f' % ms[ALPAKA]])


def table(title, head, rows):
    print('\n' + title)
    width = [max(len(x) for x in col) for col in zip(head, *rows)]
    for row in [head] + rows:
        print('  ' + '  '.join(x.ljust(w) for x, w in zip(row, width)).rstrip())


print('\nIT unpacker test on %s, input %s' % (gpus.replace(',', ' and ') or 'the GPU', src))
if checks:
    table('%s on the GPU, with the number of digis that differ between the unpackers, %s being the CPU one,\n'
          'and the packed digis, and of rows that differ from the serial backend:' % (ALPAKA, CPU),
          ['raw data', 'result', 'events', 'GPU digis', 'GPU-packed', 'GPU-CPU', 'CPU-packed', 'GPU-serial', ''], checks)
if timing:
    table('time per event, KEEP, one event at a time:', ['unpacker', 'where', 'ms'], timing)
print('\n%s; logs: %s' % ('%d of %d jobs NOT GOOD' % (failed, len(checks) + len(lines('timing.txt'))) if failed
                          else 'all good', out))
sys.exit(failed > 0)
EOP
