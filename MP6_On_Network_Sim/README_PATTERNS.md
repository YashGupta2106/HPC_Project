# MP6_Hybrid: Multi-Pattern RDMA Communication

This project implements three different RDMA network communication patterns using SoftRoCE:

## Communication Patterns

### 1. Broadcast (1:N) - **Original Implementation**

One sender broadcasts data to N receivers simultaneously.

```
Sender ──┬──> Receiver 1
         ├──> Receiver 2
         └──> Receiver N
```

**Use Cases**: Content distribution, model broadcasting, cache warming

**Components**:

- `sender.cpp` - Broadcasts to multiple receivers
- `receiver.cpp` - Receives data from sender
- `run_cluster.sh` - Orchestration script

**Usage**:

```bash
sudo ./run_cluster.sh
```

---

### 2. Aggregation (N:1) - **New**

Multiple senders send data to a single aggregator that collects all data.

```
Sender 1 ──┐
Sender 2 ──┤──> Aggregator
Sender N ──┘
```

**Use Cases**: Log aggregation, metric collection, gradient aggregation (distributed ML)

**Components**:

- `aggregator.cpp` - Collects data from N senders
- `n1_sender.cpp` - Sends data to aggregator
- `run_aggregation.sh` - Orchestration script

**Usage**:

```bash
# Aggregate from 3 senders
sudo ./run_aggregation.sh 3

# Check aggregated outputs
ls -lh aggregated_*
```

**Details**:

- Aggregator pre-allocates separate buffer regions for each sender
- Each sender compresses and sends its own file
- Aggregator decompresses and saves each file separately
- Supports multi-rail RDMA

---

### 3. Ring Transfer - **New**

Nodes form a ring where data flows sequentially from one node to the next.

```
Node 1 ──> Node 2 ──> Node 3 ──> Node N
(FIRST)    (MIDDLE)   (MIDDLE)    (LAST)
```

**Use Cases**: Pipeline processing, token ring protocols, distributed checksumming

**Components**:

- `ring_node.cpp` - Dual-role node (receiver + sender)
- `run_ring.sh` - Orchestration script

**Node Roles**:

- **FIRST**: Only sends (loads input file)
- **MIDDLE**: Receives from predecessor, forwards to successor
- **LAST**: Only receives (saves output file)

**Usage**:

```bash
# Create 4-node ring
sudo ./run_ring.sh 4

# Verify output in last node's namespace
sudo ip netns exec node4 ls -lh ring_output_*
```

**Details**:

- Data is compressed once at the first node
- Middle nodes forward data without modification (pass-through)
- Last node decompresses and saves the final output
- Each hop uses RDMA WRITE for transfer

---

## Architecture

### Shared Components

All patterns share common RDMA infrastructure:

| Component          | Description                                           |
| ------------------ | ----------------------------------------------------- |
| `m6_common.h`      | Common definitions, constants, QP exchange structures |
| `compress.cpp/h`   | LZ4 compression/decompression                         |
| Multi-rail support | Automatic striping across multiple RDMA devices       |
| Flow control       | CQ-based flow control to prevent queue overflow       |

### Network Setup

Uses Linux network namespaces to simulate multi-node cluster:

```bash
# Setup SoftRoCE cluster (run once)
sudo ./setup_softroce_cluster.sh 3

# Verify setup
sudo ./list_nodes.sh
```

**Network Topology**:

- Bridge `br0` at 192.168.10.1 (host)
- Node namespaces: `node1`, `node2`, ...
- Each node: 192.168.10.2, 192.168.10.3, ...
- SoftRoCE devices in each namespace

---

## Building

```bash
make clean
make
```

**Binaries produced**:

- `sender`, `receiver` - Broadcast pattern
- `aggregator`, `n1_sender` - Aggregation pattern
- `ring_node` - Ring pattern

---

## Performance Characteristics

| Pattern               | Latency           | Bandwidth       | Scalability    | Use Case            |
| --------------------- | ----------------- | --------------- | -------------- | ------------------- |
| **Broadcast (1:N)**   | Low               | High (parallel) | O(N) bandwidth | Wide distribution   |
| **Aggregation (N:1)** | Medium            | High (parallel) | O(N) bandwidth | Data collection     |
| **Ring Transfer**     | High (sequential) | Moderate        | O(N) latency   | Pipeline processing |

**Broadcast** achieves the highest aggregate throughput because all transfers happen in parallel.

**Aggregation** has similar throughput to broadcast but in reverse (many → one).

**Ring** has the highest latency (data must pass through all hops sequentially) but uses minimal resources at each node.

---

## File Organization

```
MP6_Hybrid/
├── m6_common.h              # Shared definitions
├── compress.cpp/h           # Compression utilities
│
├── sender.cpp               # Broadcast: 1->N sender
├── receiver.cpp             # Broadcast: receiver
├── run_cluster.sh           # Broadcast: orchestration
│
├── aggregator.cpp           # Aggregation: N->1 aggregator
├── n1_sender.cpp            # Aggregation: sender
├── run_aggregation.sh       # Aggregation: orchestration
│
├── ring_node.cpp            # Ring: bidirectional node
├── run_ring.sh              # Ring: orchestration
│
├── setup_softroce_cluster.sh  # Network namespace setup
├── list_nodes.sh            # Verify network setup
└── Makefile                 # Build all patterns
```

---

## Testing

### Quick Test (Broadcast)

```bash
sudo ./run_cluster.sh
# Check received files in namespaces
sudo ip netns exec node1 ls -lh received_*
```

### Quick Test (Aggregation)

```bash
sudo ./run_aggregation.sh 2
# Check aggregated files on host
ls -lh aggregated_*
```

### Quick Test (Ring)

```bash
sudo ./run_ring.sh 3
# Check final output in last node
sudo ip netns exec node3 ls -lh ring_output_*
```

### Performance Comparison

```bash
# Create 100MB test file
dd if=/dev/urandom of=perf_test.bin bs=1M count=100

# Test broadcast
time sudo ./run_cluster.sh

# Test aggregation (modify run_aggregation.sh to use perf_test.bin)
time sudo ./run_aggregation.sh 2

# Test ring
time sudo ./run_ring.sh 3
```

---

## Design Principles

1. **Non-invasive**: New patterns don't modify existing broadcast implementation
2. **Minimal**: Simple, focused implementations without unnecessary complexity
3. **Reusable**: Common RDMA infrastructure shared across all patterns
4. **Testable**: Each pattern has standalone orchestration script
5. **Scalable**: Multi-rail support for all patterns

---

## Troubleshooting

**Problem**: `ibv_get_device_list failed`

- **Solution**: Ensure SoftRoCE is set up: `sudo ./setup_softroce_cluster.sh 3`

**Problem**: Connection timeout

- **Solution**: Verify namespaces exist: `sudo ip netns list`
- Check network connectivity: `ping 192.168.10.2`

**Problem**: Ring node hangs

- **Solution**: Ensure nodes are launched in reverse order (last to first)
- Check TCP port 12345 is not already in use

**Problem**: Compilation errors

- **Solution**: Install dependencies: `sudo apt-get install libibverbs-dev liblz4-dev`

---

## Future Enhancements

- [ ] Add data reduction operations in aggregator (sum, max, etc.)
- [ ] Support closed ring topology (wrap-around)
- [ ] Add transformation logic in ring middle nodes
- [ ] Performance telemetry integration
- [ ] Fault tolerance (handle node failures)

---

## References

- Original broadcast implementation: See `README_GCP.md`
- RDMA programming guide: See InfiniBand Verbs documentation
- SoftRoCE setup: See `setup_softroce_cluster.sh`
