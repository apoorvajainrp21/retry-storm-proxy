#!/bin/bash
# Three proxies share a limit of 12, while the counter and then a proxy crash.
# usage: bash run_cluster.sh
cd "$(dirname "$0")" || exit 1
FLAGS="-std=c++17 -O2 -Wall -Wextra -pthread"
for PROGRAM in server proxy counter cluster_load limiter_test limit_share_test; do
    c++ $FLAGS $PROGRAM.cpp -o $PROGRAM || exit 1
done
./limiter_test > checks.log && ./limit_share_test >> checks.log || { cat checks.log; exit 1; }
echo "All checks pass"

trap 'kill $(jobs -p) 2>/dev/null; wait 2>/dev/null' EXIT
./server 9000 > server.log &
./counter > counter.log &
COUNTER=$!
disown $COUNTER   # it gets killed on purpose, so keep the shell quiet about it
sleep 1
./proxy 8001 A 12 3 > proxy_a.log &
./proxy 8002 B 12 3 > proxy_b.log &
PROXY_B=$!
disown $PROXY_B
./proxy 8003 C 12 3 > proxy_c.log &
sleep 1

{
    sleep 10; echo "      <- counter crashes, and traffic moves from A to B"; kill -9 $COUNTER
    sleep 13; echo "      <- counter is back"; exec ./counter >> counter.log
} &
{ sleep 34; echo "      <- proxy B crashes"; kill -9 $PROXY_B; } &
./cluster_load 48 | tee cluster.txt
