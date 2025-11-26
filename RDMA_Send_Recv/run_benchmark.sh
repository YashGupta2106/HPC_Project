#!/bin/bash

# Compile
echo "Compiling..."
g++ -std=c++17 -o server server.cpp -libverbs -lpthread
g++ -std=c++17 -o client client.cpp -libverbs -lpthread

if [ $? -ne 0 ]; then
    echo "Compilation failed!"
    exit 1
fi

# Parameters
FILE_SIZES=(10485760 104857600 524288000 1073741824 1610612736 2147483648) # 10MB, 100MB, 500MB, 1GB, 1.5GB, 2GB
CHUNK_SIZES=(65536 262144 1048576 4194304) # 64KB, 256KB, 1MB, 4MB
WINDOW_SIZE=8
SERVER_IP="127.0.0.1"
RESULTS_FILE="results.csv"

# Initialize CSV
echo "FileSize_Bytes,ChunkSize_Bytes,WindowSize,Throughput_Mbps,Time_Sec" > $RESULTS_FILE

# Start Server
echo "Starting Server..."
./server > server.log 2>&1 &
SERVER_PID=$!
sleep 2 # Wait for server to start

# Benchmark Loop
for fsize in "${FILE_SIZES[@]}"; do
    for csize in "${CHUNK_SIZES[@]}"; do
        echo "Running: Size=$fsize Chunk=$csize Window=$WINDOW_SIZE"
        
        # Run Client and capture output
        OUTPUT=$(./client $SERVER_IP $fsize $csize $WINDOW_SIZE)
        
        if [ $? -eq 0 ]; then
            # Parse JSON (simple parsing assuming fixed format)
            throughput=$(echo $OUTPUT | grep -o '"throughput_mbps": [0-9.]*' | cut -d' ' -f2)
            time_sec=$(echo $OUTPUT | grep -o '"time_sec": [0-9.]*' | cut -d' ' -f2)
            
            echo "$fsize,$csize,$WINDOW_SIZE,$throughput,$time_sec" >> $RESULTS_FILE
            echo "  -> Result: $throughput Mbps"
        else
            echo "  -> Failed!"
        fi
        
        sleep 1 # Cool down
    done
done

# Cleanup
kill $SERVER_PID
echo "Benchmark complete. Results saved to $RESULTS_FILE"
