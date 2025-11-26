# RDMA File Transfer - RDMA_WRITE with Rendezvous Protocol

Minimal C++ implementation of zero-copy file transfer using RDMA_WRITE for performance comparison studies.

## Architecture

**Method**: Verbs RDMA_WRITE with rendezvous handshake

**Flow**:
1. Server allocates large MR and shares (remote_addr, rkey) via TCP socket
2. Client mmaps file, registers local MR
3. Client posts RDMA_WRITE operations directly to server's memory
4. Uses sliding window of unsignaled WRs with periodic signaled completions
5. True zero-copy transfer with kernel bypass

## Prerequisites

### Soft-RoCE Setup on Google Cloud VM

1. **Verify RoCE is loaded**:
```bash
lsmod | grep rdma
# Should see: rdma_rxe, ib_core, etc.
```

2. **Check RDMA devices**:
```bash
ibv_devices
# Should show: rxe0 or similar
```

3. **If Soft-RoCE not configured, set it up**:
```bash
sudo rdma link add rxe0 type rxe netdev eth0
ibv_devices  # Verify rxe0 appears
```

4. **Install development libraries**:
```bash
sudo apt-get update
sudo apt-get install -y libibverbs-dev librdmacm-dev build-essential
```

5. **Enable hugepages (optional, for better performance)**:
```bash
echo 1024 | sudo tee /proc/sys/vm/nr_hugepages
cat /proc/meminfo | grep Huge
```

## Build

```bash
make
```

This produces two executables:
- `rdma_server` - Receiver side
- `rdma_client` - Sender side

## Usage

### Basic Transfer

**Terminal 1 (Server/Receiver)**:
```bash
./rdma_server -p 18515 -o received_file.dat
```

**Terminal 2 (Client/Sender)**:
```bash
./rdma_client <server_ip> /path/to/large_file.dat -p 18515
```

For localhost testing on same VM:
```bash
./rdma_client 127.0.0.1 test_file.dat
```

### Create Test File

```bash
# Create 1GB test file
dd if=/dev/urandom of=test_1gb.dat bs=1M count=1024

# Verify transfer
md5sum test_1gb.dat
md5sum received_file
```

## Configuration Options

### Server Options

```bash
./rdma_server [options]
  -p <port>          Port number (default: 18515)
  -s <size>          Buffer size in MB (default: 4096 MB)
  -o <output>        Output file path (default: received_file)
  -h                 Show help
```

### Client Options

```bash
./rdma_client <server_ip> <file_path> [options]
  -p <port>          Port number (default: 18515)
  -c <size>          Chunk size in KB (default: 1024 KB)
  -w <window>        Outstanding WR window (default: 16)
  -r <ratio>         Signaled ratio - signal every Nth WR (default: 8)
  -h                 Show help
```

## Performance Tuning

### Key Tuning Knobs

1. **Chunk Size** (`-c`):
   - Larger chunks → fewer WRs, better throughput, higher latency
   - Recommended: 1024-4096 KB for large files
   ```bash
   ./rdma_client 192.168.1.10 file.dat -c 4096
   ```

2. **Window Size** (`-w`):
   - More outstanding WRs → better bandwidth utilization
   - Limited by QP capabilities (max_send_wr)
   - Recommended: 16-64 for GbE, 128-256 for high-speed networks
   ```bash
   ./rdma_client 192.168.1.10 file.dat -w 64
   ```

3. **Signaled Ratio** (`-r`):
   - Higher ratio → fewer completions, less CPU overhead
   - Too high → delayed error detection, potential queue overflow
   - Recommended: 8-16 for most workloads
   ```bash
   ./rdma_client 192.168.1.10 file.dat -r 16
   ```

### Optimal Configurations

**For 10GbE Soft-RoCE**:
```bash
./rdma_client <ip> file.dat -c 2048 -w 32 -r 8
```

**For 100GbE or high-performance hardware**:
```bash
./rdma_client <ip> file.dat -c 4096 -w 128 -r 16
```

**For low-latency (smaller files < 100MB)**:
```bash
./rdma_client <ip> file.dat -c 256 -w 8 -r 4
```

## Troubleshooting

### Issue: "No RDMA devices found"
```bash
# Check if RoCE module loaded
lsmod | grep rdma_rxe

# Reload if needed
sudo modprobe rdma_rxe
sudo rdma link add rxe0 type rxe netdev eth0
```

### Issue: "Failed to register MR"
- Increase locked memory limit:
```bash
ulimit -l unlimited
# Or add to /etc/security/limits.conf:
# * soft memlock unlimited
# * hard memlock unlimited
```

### Issue: "Connection timeout"
- Check firewall allows port 18515:
```bash
sudo ufw allow 18515/tcp
```
- Verify network connectivity:
```bash
ping <server_ip>
```

### Issue: "Hugepages allocation failed"
```bash
# Configure hugepages
echo 2048 | sudo tee /proc/sys/vm/nr_hugepages
# Verify
cat /proc/meminfo | grep HugePages_Free
```

### Issue: Low throughput on Soft-RoCE
- Soft-RoCE is CPU-bound, performance varies by VM instance type
- Use CPU-optimized instances (c2, c2d families on GCP)
- Check CPU utilization: `htop` or `mpstat`

## Benchmarking Against MPI

To compare with MPI:

```bash
# This implementation
time ./rdma_client <ip> large_file.dat

# MPI baseline (example)
mpirun -n 2 --hostfile hosts mpi_file_transfer large_file.dat
```

**Expected advantages over untuned MPI**:
- 20-40% lower CPU utilization (check with `pidstat`)
- More consistent tail latencies (use `perf stat`)
- Better throughput for large contiguous files (>1GB)

## Implementation Details

**Zero-copy guarantees**:
- Client: file mmap'd, no userspace buffer copy
- Server: direct RDMA_WRITE to pre-registered MR
- No intermediate buffering or packetization

**Key optimizations**:
- Unsignaled WRs reduce completion queue overhead
- Sliding window prevents send queue overflow
- Hugepages reduce TLB misses
- MR caching (implicit via persistent registration)

**Weaknesses handled**:
- Rendezvous handshake adds ~1 RTT latency (unavoidable for RDMA_WRITE)
- No built-in resume/checkpoint (add per-chunk ACKs if needed)
- Careful signaled WR management prevents queue overruns

## Files

- `rdma_common.h` - Shared structures, QP helpers, connection utilities
- `rdma_server.cpp` - Receiver: allocates MR, receives file
- `rdma_client.cpp` - Sender: mmaps file, performs RDMA_WRITE
- `Makefile` - Build configuration

## License

MIT - Use freely for research and comparison studies.