#!/bin/bash
# Checks the Alpaka IT unpacker (Phase2ITRawToPixelProducer) on a GPU against the CPU one (RawToPixelProducer):
#   digis   the digis of both, in every packing mode and from deliberately damaged raw data, 8 events at a time
#   timing  the time per event of both, one event at a time, the GPU synchronised so that its kernels are included
# After cmsenv:
#   ./Phase2ITUnpackTest.sh                   both parts, 100 events (20 for the damaged data)
#   ./Phase2ITUnpackTest.sh 20                fewer events
#   PART=digis ./Phase2ITUnpackTest.sh        one part, digis or timing
#   BLOCK="64 128" ./Phase2ITUnpackTest.sh    the block sizes to time, default 32 64 128 256
#   CUDA_VISIBLE_DEVICES=1 ./Phase2ITUnpackTest.sh   one GPU; otherwise digis uses all of them, timing the first
#   GPU=gpu-amd ./Phase2ITUnpackTest.sh       an AMD GPU
#   IN=file:/path/a.root ./Phase2ITUnpackTest.sh   the input, default the first file of the 20_1_0_pre4 TTbar skim in
#                                             INDIR, or without that directory the cfg's RelVal file over xrootd
set -u

HERE=$(cd "$(dirname "$0")" && pwd)
N=${1:-100}
PARTS=${PART:-digis timing}
BLOCKS=${BLOCK:-32 64 128 256}
GPU=${GPU:-gpu-nvidia}
INDIR=${INDIR-/nfs/cms/tracktrigger/sjeon_1/skimmed_GEN-SIM-DIGI-RAW/CMSSW_20_1_0_pre4/RelValTTbar_14TeV/GEN-SIM-DIGI-RAW/PU_200X_mcRun4_realistic_v1_SpecialRV311_Run4D112_RAW-v1}

case $N in '' | *[!0-9]* | 0) echo "usage: $0 [events]"; exit 1 ;; esac
case $BLOCKS in *[!0-9\ ]*) echo "BLOCK must be block sizes separated by spaces, e.g. BLOCK=\"64 128\""; exit 1 ;; esac
for p in $PARTS; do
  case $p in digis | timing) ;; *) echo "PART must be digis or timing"; exit 1 ;; esac
done
case $GPU in
  gpu-nvidia) TOOL=cuda ;;
  gpu-amd) TOOL=rocm ;;
  *) echo "GPU must be gpu-nvidia or gpu-amd"; exit 1 ;;
esac
command -v cmsRun > /dev/null || { echo "cmsRun not found: run cmsenv first"; exit 1; }
${TOOL}IsEnabled > /dev/null 2>&1 || { echo "CMSSW can't use a GPU here (${TOOL}IsEnabled)"; exit 1; }
# the visible GPUs in the order the jobs number them
GPUS=$(${TOOL}ComputeCapabilities 2> /dev/null | sed -E 's/^ *[0-9]+ +[^ ]+ +//' | paste -sd, -)

IN=${IN:-}
[ -z "$IN" ] && [ -n "$INDIR" ] && IN=$(ls "$INDIR"/*.root 2> /dev/null | head -1 | sed 's|^|file:|')
if [ -z "$IN" ]; then
  voms-proxy-info -exists > /dev/null 2>&1 ||
    { echo "the default input is read over xrootd: run voms-proxy-init --voms cms first"; exit 1; }
fi

OUT=$PWD/unpacktest_$(date +%Y%m%d_%H%M%S)
mkdir -p "$OUT" || exit 1
run() {
  local name=$1 cfg=$2
  shift 2
  echo "=== $name: $*"
  (cd "$OUT" && cmsRun "$HERE/$cfg" "$@" ${IN:+inputFiles=$IN} > "$name.log" 2>&1)
  echo "$name $?" >> "$OUT/jobs.txt"
}

for p in $PARTS; do
  if [ $p = digis ]; then
    few=$((N < 20 ? N : 20))
    check="PixelDigiToRawAlpakaCheck_cfg.py accelerator=$GPU threads=8"
    for gap in DROP KEEP AGGREGATE; do
      run digis_$gap $check maxEvents=$N gapMode=$gap
    done
    for gap in DROP KEEP; do
      run digis_${gap}_noToT $check maxEvents=$N gapMode=$gap dropTot=1
      run digis_${gap}_damaged $check maxEvents=$few gapMode=$gap damage=all
    done
  else
    run timing_cpu PixelDigiToRawAlpakaProducer_cfg.py accelerator=cpu maxEvents=$N gapMode=KEEP timing=1
    for b in $BLOCKS; do
      run timing_gpu_b$b PixelDigiToRawAlpakaProducer_cfg.py accelerator=$GPU maxEvents=$N gapMode=KEEP timing=1 \
        syncForTiming=1 blockSize=$b
    done
  fi
done

python3 - "$OUT" "$GPUS" "${IN:-the RelVal file of the cfg}" << 'EOP'
import re
import sys

out, gpus, src = sys.argv[1:]
CPU, ALPAKA = 'RawToPixelProducer', 'Phase2ITRawToPixelProducer'
failed = False


def failure(log, code):
    """Why a job stopped: its first exception"""
    found = re.search(r"An exception of category '(\w+)'.*?Exception Message:\n(.*?)\n", log, re.S)
    return ('FAILED, exit %s%s' % (code, ': %s: %s' % found.groups() if found else ''))[:110]


def warnings(log):
    """The malformed-data warning of each unpacker, by event"""
    seen = {}
    message = r'^%MSG-w \S+:\s+\S+:(\w+) [^\n]* Event: (\d+)\n(.*?)\n%MSG'
    for label, event, text in re.findall(message, log, re.M | re.S):
        seen.setdefault(label, {})[event] = text
    return seen


digis, timing = [], []
for line in open(out + '/jobs.txt'):
    name, code = line.split()
    log = open('%s/%s.log' % (out, name), errors='replace').read()
    if name.startswith('digis'):
        gap, *more = name.split('_')[1:]
        what = gap + {'noToT': ', no ToT', 'damaged': ', damaged'}.get(''.join(more), '')
        total = re.search(r'TOTAL: events (\d+), digis (\d+) cpu and (\d+) alpaka, only cpu (\d+), only alpaka (\d+), '
                          r'rows not as serial (\d+)', log)
        events, cpu, gpu, *wrong = map(int, total.groups()) if total else [0] * 6
        if events == 0 or (code != '0' and not any(wrong)):
            digis.append([what, failure(log, code)] + [''] * 7)
            failed = True
            continue
        same = not any(wrong)
        note = ''
        if more == ['damaged']:
            seen = warnings(log)
            alike = len(seen) == 3 and len({tuple(sorted(w.items())) for w in seen.values()}) == 1
            note = 'same warnings' if alike else 'WARNINGS DIFFER'
            same = same and alike
        digis.append([what, 'same' if same else 'DIFFERENT', *total.groups(), note])
        failed = failed or not same
    else:
        report = re.findall(r'^TimeReport\s+([\d.]+)\s+[\d.]+\s+(\w+)\s*$', log, re.M)
        ms = {module: 1e3 * float(seconds) for seconds, module in report}
        if code != '0' or ALPAKA not in ms:
            timing.append([ALPAKA, name[7:], failure(log, code)])
            failed = True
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
if digis:
    table('digis on the GPU against %s, and all rows against the serial backend:' % CPU,
          ['raw data', 'result', 'events', CPU, 'GPU', 'only CPU', 'only GPU', 'rows not as serial', ''], digis)
if timing:
    table('time per event, KEEP, one event at a time:', ['unpacker', 'where', 'ms'], timing)
print('\n%s; logs: %s' % ('SOMETHING FAILED' if failed else 'all good', out))
sys.exit(failed)
EOP
