#!/bin/bash

# --- Configuration ---
SERVER_IP="10.0.2.15"
RESULTS_FILE="results.csv"

# Permutations
# Files: 10M, 100M, 500M, 1G, 1.5G, 2G
FILE_SIZES=("10M" "100M" "500M" "1G" "1.5G" "2G")

# Chunks: 64KB, 256KB, 1MB, 4MB (in bytes)
CHUNK_LABELS=("64KB" "256KB" "1MB" "4MB")
CHUNK_BYTES=("65536" "262144" "1048576" "4194304")

# --- Compilation ---
echo "--- Compiling ---"
g++ -std=c++17 -o server server.cpp -libverbs
g++ -std=c++17 -o client client.cpp -libverbs

# --- Cleanup Previous Results ---
echo "File_Size,Chunk_Size,Time_Sec,Throughput_MBps" > $RESULTS_FILE
echo "Created $RESULTS_FILE"

# --- Main Loop ---
for fsize in "${FILE_SIZES[@]}"; do
    
    # 1. Generate Test File (using fallocate for speed)
    FILENAME="test_${fsize}.dat"
    echo "------------------------------------------------"
    echo "Creating file: $FILENAME"
    fallocate -l $fsize $FILENAME
    if [ $? -ne 0 ]; then
        echo "Error creating file. Trying dd..."
        dd if=/dev/zero of=$FILENAME bs=1M count=${fsize//M/} status=none
    fi

    # 2. Iterate through Chunk Sizes
    for i in "${!CHUNK_BYTES[@]}"; do
        CHUNK_VAL=${CHUNK_BYTES[$i]}
        CHUNK_LBL=${CHUNK_LABELS[$i]}
        
        echo -n "Running: Size=$fsize, Chunk=$CHUNK_LBL ... "

        # Start Server
        ./server > /dev/null 2>&1 &
        SERVER_PID=$!
        sleep 1 # Wait for server to listen

        # Run Client and capture CSV output
        OUTPUT=$(./client $SERVER_IP $FILENAME $CHUNK_VAL)
        
        # Check if client failed
        if [ $? -ne 0 ]; then
            echo "FAILED"
        else
            echo "Success ($OUTPUT)"
            # Append to CSV
            echo "$fsize,$CHUNK_LBL,$OUTPUT" >> $RESULTS_FILE
        fi

        # Ensure Server is dead before next run
        kill $SERVER_PID 2>/dev/null
        wait $SERVER_PID 2>/dev/null
    done

    # Remove file to save space (optional, comment out if you want to keep them)
    rm $FILENAME
done

echo "------------------------------------------------"
echo "Benchmark Complete. Data saved to $RESULTS_FILE"