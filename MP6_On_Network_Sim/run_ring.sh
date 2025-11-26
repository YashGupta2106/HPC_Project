#!/bin/bash
set -e

# Number of nodes in ring
NUM_NODES=${1:-3}
BASE_IP="192.168.10"

echo "Compiling ring transfer binaries..."
make ring_node

# Create test data
if [ ! -f "ring_test.bin" ]; then
    echo "Creating 20MB test file for ring..."
    dd if=/dev/urandom of=ring_test.bin bs=1M count=20 2>/dev/null
fi

# Kill previous instances
pkill -f ring_node || true
sleep 1

echo "Setting up $NUM_NODES-node ring..."
echo "Ring topology: Node1 -> Node2 -> ... -> Node$NUM_NODES"

# Launch nodes from last to first (so listeners are ready)
# Last node
LAST_NODE=$NUM_NODES
NS_LAST="node${LAST_NODE}"
echo "Launching Node $LAST_NODE (LAST) in namespace $NS_LAST..."
ip netns exec $NS_LAST ./ring_node $LAST_NODE LAST &
sleep 2

# Middle nodes (if any)
for i in $(seq $((NUM_NODES-1)) -1 2); do
    NS="node$i"
    NEXT_NODE=$((i+1))
    NEXT_IP="${BASE_IP}.$((NEXT_NODE+1))"
    
    echo "Launching Node $i (MIDDLE) in namespace $NS -> $NEXT_IP..."
    ip netns exec $NS ./ring_node $i $NEXT_IP &
    sleep 2
done

# First node (runs on host, sends to node 2)
FIRST_NEXT_IP="${BASE_IP}.3"  # node2's IP
echo "Launching Node 1 (FIRST) on host -> $FIRST_NEXT_IP..."
./ring_node 1 $FIRST_NEXT_IP ring_test.bin

echo ""
echo "=== Ring Transfer Complete ==="
echo "Check output in namespace node$NUM_NODES: ring_output_*"
echo "To verify: sudo ip netns exec node$NUM_NODES ls -lh ring_output_*"
