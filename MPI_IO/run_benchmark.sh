#####NO CONCURRENCY########


#!/bin/bash

set -e

# Compile
echo "Compiling..."
g++ -O3 -std=c++17 server.cpp -o server -pthread
g++ -O3 -std=c++17 client.cpp -o client

PORT=5001

# Start server once in the background
echo "Starting server on port $PORT..."
./server $PORT > server.log 2>&1 &
SERVER_PID=$!

sleep 1

# Output CSV Header
echo "file_size_bytes,chunk_size_bytes,window_size,throughput_mbps,time_sec" > results.csv

# Sweep parameters
FILE_SIZES=(10485760 104857600 524288000 1073741824)  # 10MB, 100MB, 500MB, 1GB
CHUNK_SIZES=(65536 262144 1048576 4194304)             # 64KB, 256KB, 1MB, 4MB
WINDOWS=(8 32 128)
SIGNAL_RATIO=1

for fsize in "${FILE_SIZES[@]}"; do
    for csize in "${CHUNK_SIZES[@]}"; do
        for win in "${WINDOWS[@]}"; do
            echo "Running: Size=$fsize Chunk=$csize Win=$win"
            tmpfile="tmp_run_${fsize}_${csize}_${win}.log"
            : > "$tmpfile"

            # Run a single client
            ./client 127.0.0.1 $PORT "$fsize" "$csize" "$win" "$SIGNAL_RATIO" >> "$tmpfile" 2>&1

            # Extract metrics
            throughput=$(grep -o '"throughput_mbps":[^,}]*' "$tmpfile" | awk -F: '{print $2}')
            time_sec=$(grep -o '"time_sec":[^,}]*' "$tmpfile" | awk -F: '{print $2}')

            echo "$fsize,$csize,$win,$throughput,$time_sec" >> results.csv
        done
    done
done

# Stop server
echo "Stopping server (PID $SERVER_PID)..."
kill $SERVER_PID 2>/dev/null || true
wait $SERVER_PID 2>/dev/null || true

echo "Done. Results in results.csv"
