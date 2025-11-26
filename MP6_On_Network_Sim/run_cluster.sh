#!/bin/bash
set -e

# Compile
echo "Compiling..."
make clean
make

# Create a dummy file if not exists
if [ ! -f "test_data.bin" ]; then
    echo "Creating 100MB test file..."
    dd if=/dev/urandom of=test_data.bin bs=1M count=100
fi

# Setup Cluster
# sudo ./setup_softroce_cluster.sh 2

NUM_NODES=2
BASE_IP="192.168.10"
RECEIVER_IPS=""

# Kill previous instances
pkill -f receiver || true

# Launch Receivers
for i in $(seq 1 $NUM_NODES); do
    NS="node$i"
    IP="${BASE_IP}.$((i+1))"
    echo "Launching Receiver in $NS ($IP)..."
    
    # We need to run the receiver inside the namespace
    # It listens on 0.0.0.0 (INADDR_ANY), so it will bind to the NS IP.
    ip netns exec $NS ./receiver &
    
    RECEIVER_IPS="$RECEIVER_IPS $IP"
done

sleep 2

# Launch Sender
echo "Launching Sender targeting: $RECEIVER_IPS"
./sender test_data.bin $RECEIVER_IPS

# Wait for receivers to finish (they exit after transfer)
wait
echo "Simulation Complete."
