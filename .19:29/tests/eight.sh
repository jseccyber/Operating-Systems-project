#!/bin/bash
# eight.sh - starts eight clients in the same second against a running server
# (row 7). Usage: tests/eight.sh [host] [port]
HOST=${1:-127.0.0.1}; PORT=${2:-5000}
C="./client $HOST $PORT"
t0=$(date +%s.%N)
for i in 1 2 3 4 5 6 7 8; do $C submit "sleep 2" 10 & done
wait
echo "eight ids in $(echo "$(date +%s.%N) - $t0" | bc) s"
