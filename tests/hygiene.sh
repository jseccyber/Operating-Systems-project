#!/bin/bash
# hygiene.sh - the zombie and descriptor checks (rows 10 and 11) against a
# running server and worker on this machine. Usage: tests/hygiene.sh [port]
PORT=${1:-5000}
C="./client 127.0.0.1 $PORT"
S=$(pgrep -x server | head -n1); W=$(pgrep -x worker | head -n1)
[ -z "$S" ] || [ -z "$W" ] && { echo "start ./server and ./worker first"; exit 1; }

echo "open descriptors before: server $(ls /proc/$S/fd | wc -l), worker $(ls /proc/$W/fd | wc -l)"
for i in $(seq 100); do last=$($C submit "echo hi" 10 | head -n1); done
until [ "$($C status $last | head -n1)" = "$last DONE 0" ]; do sleep 0.5; done
sleep 1
echo "open descriptors after:  server $(ls /proc/$S/fd | wc -l), worker $(ls /proc/$W/fd | wc -l)"
echo "children of the worker in state Z:"
ps -o pid,ppid,stat,comm --ppid $W | awk 'NR>1 && $3 ~ /Z/'
echo "(none above = no zombies)"
