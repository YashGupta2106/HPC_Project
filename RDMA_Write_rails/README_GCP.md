# Running Hybrid RDMA on Google Cloud Platform (GCP)

This guide explains how to run the Hybrid RDMA project (Verbs + Compression + Multi-rail) on GCP instances.

## 1. Prerequisites

You need two GCP instances (Sender and Receiver) running Linux (e.g., Ubuntu 20.04/22.04). They should be in the same VPC to communicate.

### Install Dependencies
Run the following on **BOTH** instances:

```bash
sudo apt-get update
sudo apt-get install -y build-essential libibverbs-dev zlib1g-dev rdma-core ibverbs-utils
```

## 2. Setup SoftRoCE (RXE)
Most GCP instances do not have physical InfiniBand hardware. You must configure SoftRoCE (RXE) to emulate RDMA over Ethernet.

Run on **BOTH** instances:

1.  **Load kernel module**:
    ```bash
    sudo modprobe rdma_rxe
    ```
2.  **Add RXE interface**:
    Find your network interface name (e.g., `ens4`):
    ```bash
    ip addr
    ```
    Add RXE to that interface (replace `ens4` with your interface):
    ```bash
    sudo rdma link add rxe0 type rxe netdev ens4
    ```
3.  **Verify**:
    ```bash
    ibv_devices
    ```
    You should see `rxe0` listed.

## 3. Build the Code
1.  Upload the `MP6_Hybrid` directory to both instances.
2.  Navigate to the directory:
    ```bash
    cd MP6_Hybrid
    ```
3.  Compile:
    ```bash
    make
    ```

## 4. Run the Application

### On the Receiver Instance:
1.  Start the receiver:
    ```bash
    ./receiver
    ```
    It will wait for a connection on port 12345.

### On the Sender Instance:
1.  Get the Receiver's Internal IP address (e.g., `10.128.0.2`).
2.  Run the sender:
    ```bash
    ./sender <RECEIVER_INTERNAL_IP>
    ```

## 5. Expected Output
-   **Sender**: Will print compression ratio, connection details, and transfer throughput.
-   **Receiver**: Will print "SUCCESS: Data verified correctly!" if the transfer and decompression were successful.
