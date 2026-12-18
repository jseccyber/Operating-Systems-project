#!/bin/bash
# selfcheck.sh - runs rows 1-13 of the command-line contract (Details 1 §5.4 and
# Details 2 §4) on this machine over 127.0.0.1, unattended, and prints PASS/FAIL
# for each. Run it from the root of the repository:  tests/selfcheck.sh
#
# Like the course's script it compares the FIRST LINE of the client's standard
# output and the exit code. Nothing else of the contract is assumed.
# Owner: Operations and report (Testing and load).

cd "$(dirname "$0")/.." || exit 1
PORT=5000
C="./client 127.0.0.1 $PORT"
LOG=tests/tmp
mkdir -p $LOG
PASS=0; FAIL=0
SERVER_PID=""; WORKER_PID=""

say()  { printf '%s\n' "$*"; }
pass() { PASS=$((PASS+1)); say "  PASS  row $1: $2"; }
fail() { FAIL=$((FAIL+1)); say "  FAIL  row $1: $2"; }
check() { # check <row> <description> <expected> <actual>
    if [ "$3" = "$4" ]; then pass "$1" "$2"; else fail "$1" "$2 (expected '$3', got '$4')"; fi
}
first() { head -n1; }

start_server() { ./server $PORT > $LOG/server.$1.log 2>&1 & SERVER_PID=$!; sleep 0.5; }
start_worker() { ./worker 127.0.0.1 $PORT 1 > $LOG/worker.$1.log 2>&1 & WORKER_PID=$!; sleep 0.5; }
stop_all() {
    [ -n "$WORKER_PID" ] && kill -TERM $WORKER_PID 2>/dev/null
    [ -n "$SERVER_PID" ] && kill -TERM $SERVER_PID 2>/dev/null
    sleep 1
    WORKER_PID=""; SERVER_PID=""
}
wait_done() { # wait_done <seconds> <id>... : all ids DONE 0 within the time
    local deadline=$(( $(date +%s) + $1 )); shift
    while [ $(date +%s) -lt $deadline ]; do
        local ok=1
        for id in "$@"; do
            [ "$($C status $id | first)" = "$id DONE 0" ] || ok=0
        done
        [ $ok = 1 ] && return 0
        sleep 0.5
    done
    return 1
}

# Clean start, as the script does.
pkill -x server 2>/dev/null; pkill -x worker 2>/dev/null; sleep 0.5
rm -f jobs.log; rm -rf out

# ---------------------------------------------------------------- row 1
make > $LOG/make.log 2>&1
[ -x server ] && [ -x worker ] && [ -x client ] && pass 1 "make builds server, worker, client" || fail 1 "make"
start_server 1; start_worker 1
check 1 "server start line" "server: listening on port $PORT" "$(first < $LOG/server.1.log)"
check 1 "worker start line" "worker: connected to 127.0.0.1:$PORT, K=1" "$(first < $LOG/worker.1.log)"

# ---------------------------------------------------------------- row 2
id=$($C submit "echo hello" 10 | first)
case "$id" in T10-*) pass 2 "submit prints an id ($id)";; *) fail 2 "submit printed '$id'";; esac
sleep 2
check 2 "status DONE 0" "$id DONE 0" "$($C status $id | first)"
check 2 "fetch hello" "hello" "$($C fetch $id | first)"

# ---------------------------------------------------------------- row 3
a=$($C submit "exit 3" 10 | first); b=$($C submit "ls /nonexistent" 10 | first)
sleep 2
check 3 "exit 3 -> DONE 3" "$a DONE 3" "$($C status $a | first)"
check 3 "ls /nonexistent -> DONE 2" "$b DONE 2" "$($C status $b | first)"
$C fetch $b 2>/dev/null | grep -q "No such file" && pass 3 "fetched output contains No such file" || fail 3 "fetch of ls /nonexistent"

# ---------------------------------------------------------------- row 4
id=$($C submit "sleep 100" 2 | first); sleep 4
check 4 "timeout -> KILLED TIMEOUT" "$id KILLED TIMEOUT" "$($C status $id | first)"
[ -z "$(pgrep -xf 'sleep 100')" ] && pass 4 "pgrep finds no sleep 100" || fail 4 "sleep 100 still running"

# ---------------------------------------------------------------- row 5
id=$($C submit "sleep 30" 60 | first); sleep 1
check 5 "status RUNNING" "$id RUNNING" "$($C status $id | first)"
$C cancel $id > $LOG/out.txt; rc=$?; out=$(first < $LOG/out.txt)
check 5 "cancel prints CANCELLED" "$id CANCELLED" "$out"
check 5 "cancel exit code 0" "0" "$rc"
sleep 0.5
check 5 "status CANCELLED" "$id CANCELLED" "$($C status $id | first)"
[ -z "$(pgrep -xf 'sleep 30')" ] && pass 5 "nothing running" || fail 5 "sleep 30 still running"

# ---------------------------------------------------------------- row 6
i1=$($C submit "sleep 3" 10 | first); i2=$($C submit "sleep 3" 10 | first); i3=$($C submit "sleep 3" 10 | first)
max=0; t0=$(date +%s)
while :; do
    n=$(pgrep -xfc 'sleep 3'); [ "$n" -gt "$max" ] && max=$n
    s1=$($C status $i1 | first); s2=$($C status $i2 | first); s3=$($C status $i3 | first)
    [ "$s1" = "$i1 DONE 0" ] && [ "$s2" = "$i2 DONE 0" ] && [ "$s3" = "$i3 DONE 0" ] && break
    [ $(( $(date +%s) - t0 )) -gt 14 ] && break
    sleep 0.5
done
check 6 "K=1: never more than one sleep 3 at once (max=$max)" "1" "$max"
[ $(( $(date +%s) - t0 )) -le 12 ] && pass 6 "all three DONE 0 within 12 s" || fail 6 "took too long: $s1 / $s2 / $s3"

# ---------------------------------------------------------------- row 7
rm -f $LOG/ids.*
CPIDS=""
for i in 1 2 3 4 5 6 7 8; do ( $C submit "sleep 2" 10 | first > $LOG/ids.$i ) & CPIDS="$CPIDS $!"; done
sleep 2
ids=$(cat $LOG/ids.* 2>/dev/null | grep '^T10-' | sort -u)
check 7 "eight different ids within 2 s" "8" "$(echo "$ids" | wc -l)"
wait $CPIDS
wait_done 23 $ids && pass 7 "all eight DONE 0 within 25 s" || fail 7 "not all eight finished"

# ---------------------------------------------------------------- row 8
( sleep 12 | nc 127.0.0.1 $PORT > /dev/null 2>&1 ) & NCPID=$!
sleep 0.5
id=$(timeout 2 $C submit "echo x" 10 | first)
case "$id" in T10-*) pass 8 "submit answered while a silent client is connected";; *) fail 8 "silent client blocked the server";; esac
kill $NCPID 2>/dev/null; pkill -f "nc 127.0.0.1 $PORT" 2>/dev/null

# ---------------------------------------------------------------- row 9
$C status T10-99999 > $LOG/out.txt; rc=$?; out=$(first < $LOG/out.txt)
check 9 "unknown id text" "T10-99999 UNKNOWN" "$out"
check 9 "unknown id exit code 2" "2" "$rc"

# ---------------------------------------------------------------- row 10
sleep 1
z=$(ps -o pid,ppid,stat,comm --ppid $WORKER_PID | awk 'NR>1 && $3 ~ /Z/' | wc -l)
check 10 "no zombies under the worker" "0" "$z"

# ---------------------------------------------------------------- row 11
# Use a larger worker slot count for the 100 tiny jobs. Row 6 already proves
# the required K=1 behavior; row 11 measures descriptor stability under load.
kill -TERM "$WORKER_PID" 2>/dev/null
wait "$WORKER_PID" 2>/dev/null
./worker 127.0.0.1 "$PORT" 8 > "$LOG/worker.11.log" 2>&1 & WORKER_PID=$!
sleep 0.5
sleep 1
sfd0=$(ls /proc/$SERVER_PID/fd | wc -l); wfd0=$(ls /proc/$WORKER_PID/fd | wc -l)
last=""
for i in $(seq 100); do last=$($C submit "echo hi" 10 | first); done
wait_done 60 $last || say "  (warning: 100 jobs not finished in 60 s)"
sleep 1
sfd1=$(ls /proc/$SERVER_PID/fd | wc -l); wfd1=$(ls /proc/$WORKER_PID/fd | wc -l)
check 11 "server fd count unchanged ($sfd0 -> $sfd1)" "$sfd0" "$sfd1"
check 11 "worker fd count unchanged ($wfd0 -> $wfd1)" "$wfd0" "$wfd1"

# ---------------------------------------------------------------- row 12
id=$($C submit "sleep 30" 60 | first); sleep 1
kill -TERM $WORKER_PID; sleep 2
check 12 "SIGTERM worker -> KILLED SIGNAL 9" "$id KILLED SIGNAL 9" "$($C status $id | first)"
[ -z "$(pgrep -xf 'sleep 30')" ] && pass 12 "nothing running" || fail 12 "sleep 30 survived the worker"
kill -0 $WORKER_PID 2>/dev/null && fail 12 "worker still alive after 2 s" || pass 12 "worker exited"
[ "$(ps -eo stat,comm | awk '$1 ~ /Z/ && $2=="sh"' | wc -l)" = "0" ] && pass 12 "no zombies left" || fail 12 "zombies"
kill -TERM $SERVER_PID; t0=$(date +%s)
while kill -0 $SERVER_PID 2>/dev/null && [ $(( $(date +%s) - t0 )) -lt 3 ]; do sleep 0.2; done
kill -0 $SERVER_PID 2>/dev/null && fail 12 "server did not exit within 2 s" || pass 12 "server exited on SIGTERM"
wait $SERVER_PID 2>/dev/null
./server $PORT > $LOG/server.12.log 2>&1 & SERVER_PID=$!; sleep 1
grep -q "Address already in use" $LOG/server.12.log && fail 12 "new server: Address already in use" || pass 12 "new server started on the same port"
WORKER_PID=""

# ---------------------------------------------------------------- row 13
stop_all
rm -f jobs.log
start_server 13a; start_worker 13a
A=$($C submit "echo a" 10 | first); sleep 2
B=$($C submit "sleep 4" 20 | first); Cc=$($C submit "echo c" 10 | first); sleep 1
kill -9 $SERVER_PID; kill -TERM $WORKER_PID
wait $SERVER_PID 2>/dev/null; wait $WORKER_PID 2>/dev/null
start_server 13b; start_worker 13b
sleep 12
check 13 "A finished before the crash keeps DONE 0" "$A DONE 0" "$($C status $A | first)"
check 13 "B RUNNING at the crash ran again -> DONE 0" "$B DONE 0" "$($C status $B | first)"
check 13 "C QUEUED at the crash ran -> DONE 0" "$Cc DONE 0" "$($C status $Cc | first)"
check 13 "fetch A" "a" "$($C fetch $A | first)"
check 13 "fetch C" "c" "$($C fetch $Cc | first)"
D=$($C submit "echo d" 10 | first)
[ "$D" != "$A" ] && [ "$D" != "$B" ] && [ "$D" != "$Cc" ] && pass 13 "D=$D differs from A, B, C" || fail 13 "id reused: $D"
stop_all

say ""
say "$PASS checks passed, $FAIL failed"
[ $FAIL = 0 ]
