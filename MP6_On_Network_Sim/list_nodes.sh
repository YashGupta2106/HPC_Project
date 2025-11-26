#!/bin/bash
# Helper script to list the IPs of the simulated nodes

echo "=== Virtual Cluster Status ==="
echo "Host (Sender) Bridge IP:"
ip -4 addr show br0 | grep inet | awk '{print $2}' || echo "Not setup"

echo ""
echo "Virtual Nodes (Receivers):"
if [ -z "$(ip netns list)" ]; then
    echo "No nodes found. Run ./setup_softroce_cluster.sh first."
else
    for ns in $(ip netns list | cut -d' ' -f1); do
        IP=$(ip netns exec $ns ip -4 addr show eth0 | grep inet | awk '{print $2}')
        echo "  $ns: $IP"
    done
fi
