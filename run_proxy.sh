#!/bin/bash
# Checks limiter.h, then runs the retry storm (3 retries) through the proxy.
# usage: bash run_proxy.sh [seconds] [slow_ms] [budget]
#   slow_ms  10000 acts like a freeze
#   budget   retries allowed, as a percentage of new requests (default: no limit)
cd "$(dirname "$0")" || exit 1
FLAGS="-std=c++17 -O2 -Wall -Wextra -pthread"
for PROGRAM in server loadgen proxy limiter_test; do
    c++ $FLAGS $PROGRAM.cpp -o $PROGRAM || exit 1
done
./limiter_test || { echo "Fix limiter.h, then run this again."; exit 1; }

trap 'kill $SERVER $PROXY 2>/dev/null' EXIT
./server 9000 > server.log &
SERVER=$!
sleep 1
./proxy > proxy.log &
PROXY=$!
sleep 1
./loadgen 3 "${1:-60}" 8000 "${2:-1000}" ${3:+"$3"} | tee with_proxy.txt
echo "Saved with_proxy.txt; proxy.log shows the limit each second"
