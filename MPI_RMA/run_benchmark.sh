#!/bin/bash

# Configuration
BINARY="./mpi_rma_large"
OUTPUT_CSV="results.csv"

# Compile
echo "Compiling..."
mpic++ -O3 MP5/MP5_mpi_rma_large.cpp -o mpi_rma_large
if [ $? -ne 0 ]; then
    echo "Compilation failed!"
    exit 1
fi

# Initialize CSV
echo "concurrency,file_size,chunk_size,window_size,signal_ratio,throughput_mbps,time_sec,p50_latency_ms,p90_latency_ms,p99_latency_ms" > $OUTPUT_CSV

# Parameters
CONCURRENCIES=(1 2 4)
FILE_SIZES=(10485760 104857600 524288000 1073741824) # 10MB, 100MB, 500MB, 1GB
CHUNK_SIZES=(65536 262144 1048576 4194304) # 64KB, 256KB, 1MB, 4MB
WINDOWS=(8 32 128)
SIGNALS=(1 32 128) # 1 means every op, 32 means every 32nd

# Loop
for np in "${CONCURRENCIES[@]}"; do
    for fsize in "${FILE_SIZES[@]}"; do
        for chunk in "${CHUNK_SIZES[@]}"; do
            for win in "${WINDOWS[@]}"; do
                for sig in "${SIGNALS[@]}"; do
                    
                    # MPI requires np+1 ranks (1 server + np clients)
                    total_ranks=$((np + 1))
                    
                    echo "Running: NP=$np Size=$fsize Chunk=$chunk Win=$win Sig=$sig"
                    
                    # Run MPI
                    # We use --oversubscribe because we might exceed cores on a VM
                    output=$(mpirun --oversubscribe -np $total_ranks $BINARY "0.0.0.0" $fsize $chunk $win $sig)
                    
                    # Parse JSON lines (one per client)
                    # We just take the first valid JSON line we find (or all?)
                    # The prompt says "Client... prints a single line of JSON".
                    # If multiple clients, we might get multiple lines.
                    # Let's average them or just append all.
                    # For simplicity, we append all.
                    
                    while IFS= read -r line; do
                        if [[ $line == \{* ]]; then
                            # Extract values using grep/sed/awk (simple JSON parsing)
                            thru=$(echo $line | grep -o '"throughput_mbps": [0-9.]*' | cut -d' ' -f2)
                            time=$(echo $line | grep -o '"time_sec": [0-9.]*' | cut -d' ' -f2)
                            p50=$(echo $line | grep -o '"p50_latency_ms": [0-9.]*' | cut -d' ' -f2)
                            p90=$(echo $line | grep -o '"p90_latency_ms": [0-9.]*' | cut -d' ' -f2)
                            p99=$(echo $line | grep -o '"p99_latency_ms": [0-9.]*' | cut -d' ' -f2)
                            
                            echo "$np,$fsize,$chunk,$win,$sig,$thru,$time,$p50,$p90,$p99" >> $OUTPUT_CSV
                        fi
                    done <<< "$output"
                    
                done
            done
        done
    done
done

echo "Done. Results in $OUTPUT_CSV"
