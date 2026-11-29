#!/bin/bash
# A/B test of nanovgXC changes: renders all nvgtest scenes w/ nanovgXC/src from BASE_REV (default HEAD) and w/
#  the working tree, then compares exactly.  Only nanovgXC/src is taken from BASE_REV; nvgtest itself, glad, stb
#  and fonts come from the working tree.
# usage: ab.sh [-r BASE_REV | -s BASE_SRC_DIR] [-b NFRAMES] [-g GROUPS] [-t TILINGS] [-q] [-a] [-o OUTDIR]
#  [-- extra nvgtest args]
#  -s BASE_SRC_DIR: use this directory (containing nanovg.c etc.) as baseline instead of a git revision, e.g. to
#   isolate one of several uncommitted changes
#  -b NFRAMES: also benchmark both builds after comparing, alternating base and new ROUNDS times (default 2) per
#   config, w/ nvgtest args from BENCH_ARGS (';'-separated, each run separately; default from -g), configs from
#   BENCH_CONFIGS (default all); prints a summary of median "flush" time over rounds
#  -g GROUPS: benchmark only these comma-separated scene groups (default all): text (text pages at 4K, draws
#   submitted 10x per frame), write (handwriting pages), svg (tiger), paths (big, small, axis-aligned); the
#   non-text groups run at 1080p 5x.  Use to focus on where a change is expected to matter.
#  -q: quick: compare and benchmark only the sdf-srgb config, -b 10 if -b not given (for iterating; finish w/ a
#   full run: all configs, more rounds)
#  -a: run on Android device (adb; arm64): builds w/ NDK, pushes to /data/local/tmp/nvgtest, pulls images back;
#   nvgtest is pinned (taskset) to one of the fastest cores the adb shell may use, w/ a busy loop on another core of
#   that cluster: otherwise the scheduler may put nvgtest on little cores, and the governor clocks the cluster down
#   while nvgtest waits for the GPU (S22: 0.84 vs 1.87 GHz; nanovg CPU time ~3x higher, and dependent on GPU time);
#   env PIN=<hex mask> / SPIN=<hex mask> to choose cores for nvgtest / the busy loop, 0 to disable either
#  -t TILINGS: also check nanovg_sw multithreading: for each config, render the new build w/ --sw 1 single
#   threaded and w/ --threads for each comma-separated tiling (e.g. 2x2,3x2,5x1) and compare; differences of +-1
#   are allowed (w/ tiles split in x, winding from edges left of a tile is summed in a different order), larger
#   ones fail
# exit code 1 if any image differs (or a threaded image differs by more than 1)
set -e
set -f  # no globbing: scene patterns like write_* are passed to nvgtest
HERE=$(cd "$(dirname "$0")" && pwd)
NVGXC=$(cd "$HERE/../../nanovgXC" && pwd)
BASE=HEAD
BASESRC=
BENCH=0
ANDROID=0
OUT=$HERE/out
# ';'-separated groups of nvgtest args, each run separately: text is cheap per pixel so needs a large frame and many
#  repeats; paths are much more expensive
BGROUPSEL=text,write,svg,paths
TILINGS=
QUICK=0
ROUNDS=${ROUNDS:-2}
DEV=/data/local/tmp/nvgtest
while getopts "r:s:b:g:t:o:qa" opt; do
  case $opt in
    r) BASE=$OPTARG ;;
    s) BASESRC=$(cd "$OPTARG" && pwd) ;;
    b) BENCH=$OPTARG ;;
    o) OUT=$OPTARG ;;
    g) BGROUPSEL=$OPTARG ;;
    t) TILINGS=$OPTARG ;;
    q) QUICK=1 ;;
    a) ANDROID=1 ;;
    *) sed -n '2,28p' "$0"; exit 2 ;;
  esac
done
shift $((OPTIND - 1))
[ "$1" = "--" ] && shift
if [ $QUICK -ne 0 ]; then
  [ "$BENCH" -eq 0 ] && BENCH=10
  BENCH_CONFIGS=${BENCH_CONFIGS:-sdf-srgb}
fi
BENCH_CONFIGS=${BENCH_CONFIGS:-sdf-srgb sdf-linear summed-srgb}
# BENCH_ARGS from groups: text needs a large frame and many repeats (cheap per pixel); paths are much more expensive
if [ -z "$BENCH_ARGS" ]; then
  TEXTARGS=; PATHARGS=
  for g in ${BGROUPSEL//,/ }; do
    case $g in
      text) TEXTARGS="--size 3840x2160 --gpu-repeat 10 --scene text_page12 --scene text_page24" ;;
      write) PATHARGS="$PATHARGS --scene write_*" ;;
      svg) PATHARGS="$PATHARGS --scene svg_tiger" ;;
      paths) PATHARGS="$PATHARGS --scene paths_big --scene paths_small --scene paths_axis" ;;
      *) echo "unknown group $g"; exit 2 ;;
    esac
  done
  [ -n "$PATHARGS" ] && PATHARGS="--size 1920x1080 --gpu-repeat 5$PATHARGS"
  BENCH_ARGS=$TEXTARGS${TEXTARGS:+${PATHARGS:+;}}$PATHARGS
fi

mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
# baseline src/: extracted from git (no worktree needed) or copied from BASESRC; built in the same place either
#  way so object files and paths don't depend on which
rm -rf "$OUT/base-src"
mkdir -p "$OUT/base-src"
if [ -n "$BASESRC" ]; then
  cp -r "$BASESRC" "$OUT/base-src/src"
  echo "base: $BASESRC; new: working tree"
else
  git -C "$NVGXC" archive "$BASE" src | tar -x -C "$OUT/base-src"
  echo "base: nanovgXC $(git -C "$NVGXC" rev-parse --short "$BASE"); new: working tree"
fi
git -C "$NVGXC" status --short src
# always rebuild: extracted/copied base sources can be older than the previous base build's objects (git archive
#  uses commit time), and make variables from the environment (e.g. GLYPH_CACHE=0) aren't tracked by make
rm -rf "$OUT/build-base" "$OUT/build-new" "$OUT/build-base-android" "$OUT/build-new-android"

# host build is always needed for --compare
make -s -C "$HERE" -j2 BUILDDIR="$OUT/build-host"
if [ $ANDROID -ne 0 ]; then
  adb get-state >/dev/null || { echo "no Android device"; exit 2; }
  echo "device: $(adb shell getprop ro.product.model) ($(adb shell getprop ro.hardware))"
  if [ -z "$PIN" ]; then
    # fastest cores (max cpuinfo_max_freq) within the shell's affinity mask (S22: 0x3f, so prime core 7 is excluded)
    shellmask=$((16#$(adb shell 'taskset -p $$' | sed 's/.*: //' | tr -d '\r')))
    best=0; PIN=0
    for cpu in $(seq 0 31); do
      [ $(( (shellmask >> cpu) & 1 )) -eq 0 ] && continue
      f=$(adb shell "cat /sys/devices/system/cpu/cpu$cpu/cpufreq/cpuinfo_max_freq" 2>/dev/null | tr -d '\r')
      [ -z "$f" ] && continue
      if [ "$f" -gt "$best" ]; then best=$f; PIN=$((1 << cpu)); elif [ "$f" -eq "$best" ]; then PIN=$((PIN | (1 << cpu))); fi
    done
    # lowest of these cores for nvgtest, the others (same max freq, so presumably same cluster) for the busy loop
    if [ -z "$SPIN" ]; then
      low=$((PIN & -PIN))
      SPIN=$(printf '%x' $((PIN & ~low)))
      PIN=$low
    fi
    PIN=$(printf '%x' $PIN)
  fi
  SPIN=${SPIN:-0}
  [ "$PIN" != "0" ] && echo "nvgtest pinned to cores w/ mask 0x$PIN"
  [ "$SPIN" != "0" ] && echo "busy loop (keeps cluster clock up) on cores w/ mask 0x$SPIN"
  make -s -C "$HERE" -j2 ANDROID=1 NVGSRC="$OUT/base-src/src" BUILDDIR="$OUT/build-base-android"
  make -s -C "$HERE" -j2 ANDROID=1 BUILDDIR="$OUT/build-new-android"
  adb shell "rm -rf $DEV && mkdir -p $DEV"
  adb push "$OUT/build-base-android/nvgtest" "$DEV/nvgtest-base" >/dev/null
  adb push "$OUT/build-new-android/nvgtest" "$DEV/nvgtest-new" >/dev/null
  for f in "$NVGXC/example/fonts/Roboto-Regular.ttf" "$NVGXC/example/svg/tiger.svg" "$NVGXC/example/Opt_page1.svg" \
      "$NVGXC/../scribbleres/Intro.svg"; do
    adb push "$f" "$DEV/" >/dev/null
  done
else
  make -s -C "$HERE" -j2 NVGSRC="$OUT/base-src/src" BUILDDIR="$OUT/build-base"
  make -s -C "$HERE" -j2 BUILDDIR="$OUT/build-new"
fi

# run BUILD (base or new) w/ remaining args; on Android, --out must be a device path
run() {
  local build=$1; shift
  if [ $ANDROID -ne 0 ]; then
    local args="" a
    for a in "$@"; do args="$args '$a'"; done  # quote for device shell (scene patterns)
    local pin="" spin=":" unspin=":"
    [ "$PIN" != "0" ] && pin="taskset $PIN"
    if [ "$SPIN" != "0" ]; then
      spin="taskset $SPIN sh -c 'while :; do :; done' & SP=\$!; sleep 0.5"
      unspin="kill \$SP"
    fi
    adb shell "cd $DEV || exit 1; $spin; $pin ./nvgtest-$build $args; r=\$?; $unspin; exit \$r" 2>/dev/null
  else
    "$OUT/build-$build/nvgtest" "$@" 2>/dev/null
  fi
}

# configs: name and nvgtest args
CONFIGS=("sdf-srgb:--sdf 1 --srgb 1" "sdf-linear:--sdf 1 --srgb 0" "summed-srgb:--sdf 0 --srgb 1")
STATUS=0
for cfg in "${CONFIGS[@]}"; do
  name=${cfg%%:*}
  args=${cfg#*:}
  [ $QUICK -ne 0 ] && [[ " $BENCH_CONFIGS " != *" $name "* ]] && continue
  rm -rf "$OUT/base/$name" "$OUT/new/$name" "$OUT/diff/$name"
  mkdir -p "$OUT/base" "$OUT/new" "$OUT/diff"
  for build in base new; do
    if [ $ANDROID -ne 0 ]; then
      run $build $args --out "$DEV/out-$build-$name" "$@" >/dev/null
      adb pull "$DEV/out-$build-$name" "$OUT/$build/$name" >/dev/null
    else
      run $build $args --out "$OUT/$build/$name" "$@"
    fi
  done
  echo "== $name"
  "$OUT/build-host/nvgtest" --compare "$OUT/base/$name" "$OUT/new/$name" --diff "$OUT/diff/$name" || STATUS=1
  # nanovg_sw multithreading: threaded vs single threaded, new build
  for tiling in 1x1 ${TILINGS//,/ }; do
    [ -z "$TILINGS" ] && break
    dir=$OUT/mt/$name/$tiling
    rm -rf "$dir"
    mkdir -p "$OUT/mt/$name"
    if [ $ANDROID -ne 0 ]; then
      run new $args --sw 1 --threads $tiling --out "$DEV/out-mt-$name-$tiling" "$@" >/dev/null
      adb pull "$DEV/out-mt-$name-$tiling" "$dir" >/dev/null
    else
      run new $args --sw 1 --threads $tiling --out "$dir" "$@"
    fi
    [ $tiling = 1x1 ] && continue
    echo "== $name: nanovg_sw $tiling threads vs single thread"
    "$OUT/build-host/nvgtest" --compare "$OUT/mt/$name/1x1" "$dir" --diff "$OUT/diff/mt-$name-$tiling" \
        | awk '{ print } / DIFF / { for (i = 1; i < NF; ++i) if ($i == "max" && $(i+1) > 1) bad = 1 }
            / MISSING / { bad = 1 } END { exit bad }' || STATUS=1
  done
done

if [ "$BENCH" -gt 0 ]; then
  BENCHLOG="$OUT/bench.txt"
  : > "$BENCHLOG"
  for cfg in "${CONFIGS[@]}"; do
    name=${cfg%%:*}
    args=${cfg#*:}
    [[ " $BENCH_CONFIGS " == *" $name "* ]] || continue
    echo "== bench $name"
    for ((round = 0; round < ROUNDS; ++round)); do
      for build in base new; do
        echo "-- $build"
        IFS=';' read -ra BGROUPS <<< "$BENCH_ARGS"
        for bargs in "${BGROUPS[@]}"; do
          run $build $args --bench "$BENCH" $bargs | tee /dev/stderr | sed "s/^/$name $build /" >> "$BENCHLOG"
        done
      done
    done 2>&1
  done
  # summary: median over rounds of each run's median flush time
  echo "== summary: median flush (ms) over $ROUNDS rounds"
  awk '{ key = $1 " " $3; v[key, $2, ++n[key, $2]] = $6; keys[key] = 1 }
    function med(k, b,   m, i, j, t, a) {
      m = n[k, b]; for (i = 1; i <= m; ++i) a[i] = v[k, b, i]
      for (i = 1; i <= m; ++i) for (j = i + 1; j <= m; ++j) if (a[j] < a[i]) { t = a[i]; a[i] = a[j]; a[j] = t }
      return m % 2 ? a[(m + 1)/2] : (a[m/2] + a[m/2 + 1])/2 }
    END { for (k in keys) { b = med(k, "base"); nw = med(k, "new")
      printf "%-28s base %8.3f  new %8.3f  new/base %.3f\n", k, b, nw, nw/b } }' "$BENCHLOG" | sort
fi

[ $STATUS -eq 0 ] && echo "all images identical" || echo "images differ - see $OUT/diff"
exit $STATUS
