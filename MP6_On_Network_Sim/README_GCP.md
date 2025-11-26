# Running Hybrid RDMA on Google Cloud Platform (GCP)

This guide explains how to run the Hybrid RDMA project (Verbs + Compression + Multi-rail) on GCP instances.
It now supports **Multi-Node Simulation** using Network Namespaces and SoftRoCE.

## 1. Prerequisites

You need a GCP instance running Linux (e.g., Ubuntu 20.04/22.04).
You need `sudo` privileges.

### Install Dependencies

Run the following:

```bash
sudo apt-get update
sudo apt-get install -y build-essential libibverbs-dev zlib1g-dev rdma-core ibverbs-utils iproute2
```

## 2. Multi-Node Simulation (Single Machine)

We use Network Namespaces to simulate multiple nodes on a single machine.

### Setup

1.  **Configure Network & SoftRoCE**:
    Run the setup script to create namespaces (e.g., `node1`, `node2`) and configure SoftRoCE interfaces.

    ```bash
    sudo ./setup_softroce_cluster.sh 2  # Creates 2 nodes
    ```

2.  **Build & Run**:
    Use the orchestration script to compile the code, launch receivers in their namespaces, and run the sender.
    ```bash
    sudo ./run_cluster.sh
    ```

### How it Works

- **Receivers**: Run inside isolated network namespaces (`node1`, `node2`...). They have their own IP addresses (e.g., `192.168.10.2`, `192.168.10.3`).
- **Sender**: Runs in the root namespace. It connects to all receivers via TCP and establishes parallel RDMA connections.
- **Broadcast**: The sender reads the file once, compresses it, and then broadcasts the chunks to all receivers simultaneously using RDMA.

## 3. Manual Run (Two Physical Machines)

If you have two actual GCP instances, you can still run the legacy point-to-point mode or broadcast to multiple real IPs.

### Setup SoftRoCE (On All Machines)

```bash
sudo modprobe rdma_rxe
sudo rdma link add rxe0 type rxe netdev ens4  # Replace ens4 with your interface
```

### Run Receiver (On Machine B, C...)

```bash
./receiver
```

### Run Sender (On Machine A)

```bash
./sender <filename> <RECEIVER_IP_1> <RECEIVER_IP_2> ...
```

## 4. Expected Output

- **Sender**:
  ```
  Original Size: 104857600 bytes
  Compressed Size: 52428800 bytes (Ratio: 2.00), Time: 0.5000s
  Found 1 IB devices
  Connected to 192.168.10.2
  Connected to 192.168.10.3
  Established RDMA connections to 2 receivers
  Broadcast Complete. Time: 1.2000s, Aggregate Throughput: 85.33 MB/s
  ```
- **Receiver**:
  ```
  Receiving file: test_data.bin
  ...
  SUCCESS: Saved received data to 'received_test_data.bin'
  ```
