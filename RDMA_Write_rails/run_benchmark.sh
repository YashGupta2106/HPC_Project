#!/bin/bash

# Compile
echo "Compiling..."
CURRENT_LIMIT=$(ulimit -l)
echo "Current 'ulimit -l' (max locked memory): $CURRENT_LIMIT"
if [ "$CURRENT_LIMIT" != "unlimited" ] && [ "$CURRENT_LIMIT" != "hard" ]; then
    echo "Attempting to raise limit..."
    ulimit -l unlimited || echo "WARNING: Failed to raise ulimit. Run as root/sudo if you see 'Cannot allocate memory'."
fi
make clean
make all

if [ $? -ne 0 ]; then
    echo "Compilation failed!"
    exit 1
fi

# Start Server
echo "Starting Server..."
./server &
SERVER_PID=$!
sleep 2 # Wait for server to start

# Output CSV Header
echo "file_size_bytes,chunk_size_bytes,window_size,throughput_mbps,time_sec" > results.csv

# Benchmark Matrix
FILE_SIZES=(10485760 104857600 524288000 1073741824 1610612736 2147483648) # 10MB, 100MB, 500MB, 1GB, 1.5GB, 2GB
CHUNK_SIZES=(65536 262144 1048576 4194304) # 64KB, 256KB, 1MB, 4MB
WINDOW_SIZE=8
TARGET_IP="127.0.0.1" # Localhost for testing

for fsize in "${FILE_SIZES[@]}"; do
    for csize in "${CHUNK_SIZES[@]}"; do
        echo "Running: Size=$fsize, Chunk=$csize, Window=$WINDOW_SIZE"
        
        # Run Client and capture JSON output
        OUTPUT=$(./client $TARGET_IP $fsize $csize $WINDOW_SIZE)
        
        if [ $? -ne 0 ]; then
            echo "Client failed!"
            kill $SERVER_PID
            exit 1
        fi
        
        # Parse JSON (simple grep/sed since we know the format)
        # Expected: {"throughput_mbps": 123.45, "time_sec": 0.123}
        THROUGHPUT=$(echo $OUTPUT | grep -oP '(?<="throughput_mbps": )[^,]*')
        TIME=$(echo $OUTPUT | grep -oP '(?<="time_sec": )[^}]*')
        
        echo "$fsize,$csize,$WINDOW_SIZE,$THROUGHPUT,$TIME" >> results.csv
    done
done

# Kill Server
kill $SERVER_PID
echo "Benchmark Complete. Results saved to results.csv"
