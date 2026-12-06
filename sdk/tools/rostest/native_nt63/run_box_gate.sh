#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Runs ON the Windows 8.1 box (MSYS2 bash). Journaled and resumable: a test
# whose result file exists is not run again, so after a BSOD/reboot the same
# command continues where it stopped.
#
# Usage: run_box.sh DIR PLAN [TIMEOUT]
#   DIR   test directory on the box (holds the exes, drivers, data files)
#   PLAN  file in DIR: one "exe [test]" per line; no test = every test the
#         exe lists with --list. '#' starts a comment.
#   TIMEOUT per-test seconds (default 180)
#
# Results: DIR/results/<exe>__<test>.log, each ending with "#RC <code>".
# A test is marked started in DIR/results/<exe>__<test>.started before it
# runs; a .started without a .log after a reboot = the test crashed the box
# (it is then recorded as "#RC BOX-CRASH" and not run again).
export MSYS2_ARG_CONV_EXCL="*"
dir=$1 plan=$2 tmo=${3:-180}
cd "$dir" || exit 1
results_dir=${ROSTEST_RESULTS_DIR:-results}
mkdir -p "$results_dir" || exit 1

for s in "$results_dir"/*.started; do
    [ -e "$s" ] || continue
    log=${s%.started}.log
    [ -e "$log" ] || { echo "#RC BOX-CRASH" > "$log"; echo "BOX-CRASH: $(basename "${s%.started}")"; }
    rm "$s"
done

killtree() { taskkill.exe /F /T /IM "$1" > /dev/null 2>&1; }

runone() { # exe test
    local exe=$1 t=$2 base=$results_dir/${1%.exe}__${2//[\\\/:]/_}
    [ -e "$base.log" ] && return
    # skip.lst (incl. the kmtests that bugchecked Windows) wins over any plan
    if grep -qxF "$exe $t" skip.lst 2>/dev/null && [ -z "$UNSAFE_OK" ]; then
        echo "skipped (skip.lst): $exe $t"; return
    fi
    : > "$base.started"; sync
    local start=$SECONDS
    timeout -k 10 "$tmo" "./$exe" "$t" > "$base.tmp" 2>&1 < /dev/null
    local rc=$?
    [ $rc -eq 124 -o $rc -eq 137 ] && { killtree "$exe"; rc="TIMEOUT"; }
    printf "\n#RC %s %ss\n" "$rc" "$((SECONDS - start))" >> "$base.tmp"
    mv "$base.tmp" "$base.log"; rm "$base.started"; sync
    echo "$(date +%T) $exe $t rc=$rc"
}

listtests() { # exe -> test names
    timeout -k 5 60 "./$1" --list < /dev/null 2>/dev/null | tr -d '\r' |
        awk '/Valid test names:/{v=1;next} v&&/^ +[^ ]/{print $1}'
}

while read -r exe t rest; do
    case $exe in ''|'#'*) continue;; esac
    [ -e "$exe" ] || { echo "missing $exe"; continue; }
    if [ -n "$t" ]; then
        runone "$exe" "$t"
    else
        names=$(listtests "$exe")
        [ -n "$names" ] || { echo "#RC NOLIST" > "$results_dir/${exe%.exe}__LIST.log"; echo "NOLIST $exe"; continue; }
        for n in $names; do
            grep -qxF "$exe $n" skip.lst 2>/dev/null && continue
            runone "$exe" "$n"
        done
    fi
done < "$plan"
echo "PLAN-DONE $plan"
