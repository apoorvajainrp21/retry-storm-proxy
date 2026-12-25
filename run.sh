#!/bin/bash
# Builds both programs, then runs the same fault without and with retries.
# usage: bash run.sh [seconds]
set -e
cd "$(dirname "$0")"
SECONDS_TO_RUN=${1:-90}
FLAGS="-std=c++17 -O2 -Wall -Wextra -pthread"
c++ $FLAGS server.cpp -o server
c++ $FLAGS loadgen.cpp -o loadgen
trap 'kill $SERVER 2>/dev/null || true' EXIT
for RETRIES in 0 3; do
    ./server 9000 > server.log &      # fresh server, so each run starts empty
    SERVER=$!
    sleep 1
    ./loadgen $RETRIES $SECONDS_TO_RUN | tee "retries_$RETRIES.txt"
    kill $SERVER; wait $SERVER 2>/dev/null || true
done
echo "Saved retries_0.txt and retries_3.txt"
