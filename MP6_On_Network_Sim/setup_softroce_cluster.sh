#!/bin/bash
set -e

# Check for root privileges
if [ "$EUID" -ne 0 ]; then
  echo "Error: This script must be run as root. Please use sudo."
  exit 1
fi

# Number of nodes to simulate
NUM_NODES=${1:-2}
BASE_IP="192.168.10"

echo "Cleaning up previous setup..."
# Cleanup function
rdma link del rxe_br0 2>/dev/null || true
ip link del br0 2>/dev/null || true
for i in $(seq 1 10); do # Cleanup up to 10 potential nodes
    ip netns del node$i 2>/dev/null || true
    rdma link del rxe_node$i 2>/dev/null || true
done

echo "Setting up $NUM_NODES SoftRoCE nodes..."

# Load RXE module
modprobe rdma_rxe || echo "Module rdma_rxe already loaded or failed"

# Create bridge
ip link add br0 type bridge 2>/dev/null || true
ip link set br0 up
ip addr add ${BASE_IP}.1/24 dev br0 2>/dev/null || true

# CREATE RXE ON THE BRIDGE FOR THE SENDER
echo "Creating RXE device on bridge for sender..."
rdma link add rxe_br0 type rxe netdev br0
echo "RXE device rxe_br0 created on br0"

# Setup namespaces
for i in $(seq 1 $NUM_NODES); do
    NS="node$i"
    VETH_HOST="veth${i}_host"
    VETH_NS="veth${i}_ns"
    IP="${BASE_IP}.$((i+1))"
    RXE_NAME="rxe_node$i"

    echo "  Processing $NS ($IP)..."
    
    # Create NS
    ip netns add $NS

    # Create veth pair
    ip link add $VETH_HOST type veth peer name $VETH_NS

    # Move one end to NS
    ip link set $VETH_NS netns $NS

    # Configure Host side
    ip link set $VETH_HOST master br0
    ip link set $VETH_HOST up

    # Configure NS side
    ip netns exec $NS ip link set lo up
    ip netns exec $NS ip link set $VETH_NS name eth0
    ip netns exec $NS ip link set eth0 up
    ip netns exec $NS ip addr add $IP/24 dev eth0

    # Setup RXE in NS with UNIQUE NAME
    echo "    Adding RXE device $RXE_NAME to $NS..."
    
    if ip netns exec $NS rdma link add $RXE_NAME type rxe netdev eth0; then
        echo "    RXE device created."
        # Just list all links in the namespace to verify
        echo "    RDMA Links in $NS:"
        ip netns exec $NS rdma link show
    else
        echo "    WARNING: Failed to create RXE device inside namespace."
    fi
done

echo "Setup complete."
echo "Bridge IP: ${BASE_IP}.1"
echo "Sender RXE device: rxe_br0"
