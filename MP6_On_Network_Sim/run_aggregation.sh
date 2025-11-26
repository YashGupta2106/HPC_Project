#!/bin/bash
set -e

# Number of senders
NUM_SENDERS=${1:-3}
BASE_IP="192.168.10"

echo "Compiling N:1 aggregation binaries..."
make aggregator n1_sender

# Create test data if not exists
for i in $(seq 1 $NUM_SENDERS); do
    if [ ! -f "test_sender${i}.bin" ]; then
        echo "Creating test file for sender $i (10MB)..."
        dd if=/dev/urandom of=test_sender${i}.bin bs=1M count=10 2>/dev/null
    fi
done

# Kill previous instances
pkill -f aggregator || true
pkill -f n1_sender || true
sleep 1

# Launch Aggregator on host (receives from all senders)
echo "Launching Aggregator (expecting $NUM_SENDERS senders)..."
./aggregator $NUM_SENDERS &
AGGREGATOR_PID=$!

sleep 2

# Launch Senders in namespaces
for i in $(seq 1 $NUM_SENDERS); do
    NS="node$i"
    echo "Launching Sender $i in namespace $NS..."
    
    # Each sender connects to aggregator at bridge IP (192.168.10.1)
    ip netns exec $NS ./n1_sender test_sender${i}.bin ${BASE_IP}.1 sender${i} &
done

# Wait for aggregator to finish
wait $AGGREGATOR_PID

echo ""
echo "=== N:1 Aggregation Complete ==="
echo "Check output files: aggregated_sender*"
