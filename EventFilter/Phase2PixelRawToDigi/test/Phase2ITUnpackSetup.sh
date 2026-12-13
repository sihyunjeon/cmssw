#!/bin/bash
# Sets up a CMSSW area with the Alpaka IT unpacker and its GPU test scripts, and builds it. Needs access to GitHub,
# /cvmfs/cms.cern.ch and /cvmfs/cms-ib.cern.ch: the release is the integration build that the unpacker's PR is based on.
# The releases up to CMSSW_20_1_0_pre6 are too old for it.
#
#   ./Phase2ITUnpackSetup.sh                  the area in the current directory
#   ./Phase2ITUnpackSetup.sh /path/to/dir     the area in that directory
#   RELEASE=... ./Phase2ITUnpackSetup.sh      another release, with the IT unpacker of cms-sw/cmssw#52306 in it
#   JOBS=16 ./Phase2ITUnpackSetup.sh          build jobs, default the number of cores
set -u

RELEASE=${RELEASE:-CMSSW_20_1_X_2026-12-10-1100}
REPO=${REPO:-https://github.com/sihyunjeon/cmssw.git}
BRANCH=it_alpaka_unpacker_gputest
PACKAGES="DataFormats/Phase2TrackerDigi EventFilter/Phase2PixelRawToDigi"
export SCRAM_ARCH=${SCRAM_ARCH:-el9_amd64_gcc14}
DIR=${1:-$PWD}
JOBS=${JOBS:-$(nproc)}
TEST=EventFilter/Phase2PixelRawToDigi/test

case $JOBS in '' | *[!0-9]* | 0) echo "JOBS must be a positive number"; exit 1 ;; esac
[ -f /cvmfs/cms.cern.ch/cmsset_default.sh ] || { echo "no /cvmfs/cms.cern.ch: CMSSW comes from CVMFS"; exit 1; }
ls -d /cvmfs/cms-ib.cern.ch/sw/*/*/$SCRAM_ARCH/cms/cmssw/$RELEASE /cvmfs/cms.cern.ch/$SCRAM_ARCH/cms/cmssw/$RELEASE \
  2> /dev/null | grep -q . || { echo "no $RELEASE for $SCRAM_ARCH: is /cvmfs/cms-ib.cern.ch mounted here?"; exit 1; }

set +u
source /cvmfs/cms.cern.ch/cmsset_default.sh
set -u
mkdir -p "$DIR" && cd "$DIR" || exit 1
[ -e $RELEASE ] && { echo "$PWD/$RELEASE exists already: remove it or give another directory"; exit 1; }
echo "=== $RELEASE for $SCRAM_ARCH in $PWD"
scram project CMSSW $RELEASE > /dev/null 2>&1 || { echo "scram project failed"; exit 1; }
cd $RELEASE/src || exit 1
set +u
eval "$(scram runtime -sh)" || exit 1
set -u

echo "=== $BRANCH of $REPO"
git cms-init -q -y --upstream-only || { echo "git cms-init failed"; exit 1; }
git fetch -q "$REPO" $BRANCH || { echo "could not fetch $BRANCH from $REPO"; exit 1; }
git checkout -q -b $BRANCH FETCH_HEAD || exit 1
git cms-addpkg -q $PACKAGES || { echo "git cms-addpkg failed"; exit 1; }
git log --oneline -2 | cat
for p in $PACKAGES; do
  [ -d $p ] || { echo "$p is missing after the checkout"; exit 1; }
done

echo "=== scram b -j $JOBS, log in $CMSSW_BASE/build.log"
scram b -j $JOBS > $CMSSW_BASE/build.log 2>&1 ||
  { tail -30 $CMSSW_BASE/build.log; echo "build failed: $CMSSW_BASE/build.log"; exit 1; }
echo "compiler warnings: $(grep -c ' warning: ' $CMSSW_BASE/build.log)"
for b in Plugins PluginsPortableSerialSync PluginsPortableCudaAsync TestPlugins; do
  ls $CMSSW_BASE/lib/$SCRAM_ARCH/*EventFilterPhase2PixelRawToDigi$b.so > /dev/null 2>&1 ||
    { echo "EventFilterPhase2PixelRawToDigi$b was not built"; exit 1; }
done

echo "=== GPUs"
cudaComputeCapabilities 2>&1 || true
echo "=== patatrack-scripts, for the benchmark"
$TEST/Phase2ITUnpackBench.sh clone || exit 1
echo "=== done: cd $CMSSW_BASE/src && cmsenv"
