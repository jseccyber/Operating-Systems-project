#!/bin/bash
# policy_trace.sh - produces the trace for the report (§5 heading 3): shows
# priority with aging choosing a priority-9 job over older priority-0 jobs,
# and then an old priority-0 job overtaking a newer priority-5 job once it has
# aged. Run from the repository root with nothing else on port 5000.
cd "$(dirname "$0")/.." || exit 1
PORT=5000; C="./client 127.0.0.1 $PORT"
pkill -x server; pkill -x worker; sleep 0.5; rm -f jobs.log; rm -rf out
./server $PORT prio > tests/tmp/policy.server.log 2>&1 & S=$!
sleep 0.3
./worker 127.0.0.1 $PORT 1 > /dev/null 2>&1 & W=$!
sleep 0.3

echo "# K=1. The first job occupies the worker; the rest wait in the queue."
echo "A=$($C submit 'sleep 6' 30)        # prio 0, runs at once"
echo "B=$($C submit 'sleep 1' 30)        # prio 0, submitted first among the waiting"
echo "C=$($C submit 'sleep 1' 30 5)      # prio 5"
echo "D=$($C submit 'sleep 1' 30 9)      # prio 9, submitted last"
echo "# expected dispatch order after A: D (9), C (5), B (0)"
sleep 10
echo
echo "# Aging: E waits with prio 0 while the worker is busy for 25 s;"
echo "# after 10 s it is worth 1, after 20 s it is worth 2, so it beats a fresh prio-1 job F."
echo "X=$($C submit 'sleep 25' 60)       # keeps the worker busy"
echo "E=$($C submit 'sleep 1' 30)        # prio 0, waits and ages"
sleep 22
echo "F=$($C submit 'sleep 1' 30 1)      # prio 1, fresh: E (0 + 22/10 = 2) wins"
sleep 8
echo
echo "# server log, the dispatch lines:"
grep "sent to worker" tests/tmp/policy.server.log
kill -TERM $W $S 2>/dev/null; sleep 1
