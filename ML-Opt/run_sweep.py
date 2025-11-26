import subprocess
import time
import itertools
import os
import json
import random

# Configuration Grid
CHUNK_SIZES = [4, 64, 1024, 4096] # KB
WINDOW_SIZES = [4, 16, 64, 128]
SIGNALED_RATIOS = [1, 4, 16]
FILE_SIZES_MB = [100, 1024] # 100MB, 1GB
CONCURRENCY_LEVELS = [1, 2, 4]

SERVER_IP = "127.0.0.1" # Change to actual server IP
SERVER_PORT = 18515
OUTPUT_FILE = "sweep_results.jsonl"

def create_dummy_file(filename, size_mb):
    if not os.path.exists(filename) or os.path.getsize(filename) != size_mb * 1024 * 1024:
        print(f"Creating {size_mb}MB file: {filename}")
        with open(filename, "wb") as f:
            f.seek(size_mb * 1024 * 1024 - 1)
            f.write(b'\0')

def run_trial(chunk_kb, window, ratio, file_mb, concurrency):
    print(f"Running: Chunk={chunk_kb}KB, Win={window}, Ratio=1/{ratio}, File={file_mb}MB, Conc={concurrency}")
    
    filename = f"test_file_{file_mb}MB.dat"
    create_dummy_file(filename, file_mb)
    
    # Start Server (in background)
    # Note: In a real distributed setup, server would be already running or started via SSH.
    # Here we assume local testing or manual server start. 
    # For this script, we will try to start it locally for simplicity.
    # Start Servers (one per client to simulate concurrency without multi-threaded server)
    server_procs = []
    for i in range(concurrency):
        port = SERVER_PORT + i
        # Pass buffer size slightly larger than file to save RAM (e.g. file_mb + 10)
        # Pass unique output file to avoid write races
        server_cmd = ["./rdma_server", "-p", str(port), "-s", str(file_mb + 10), "-o", f"recv_{i}.dat"]
        server_procs.append(subprocess.Popen(server_cmd))
    
    time.sleep(1) # Wait for servers
    
    clients = []
    for i in range(concurrency):
        port = SERVER_PORT + i
        cmd = [
            "./rdma_client", SERVER_IP, filename,
            "-p", str(port),
            "-c", str(chunk_kb),
            "-w", str(window),
            "-r", str(ratio),
            "-n", str(concurrency)
        ]
        clients.append(subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE))
    
    # Wait for all clients
    for p in clients:
        stdout, stderr = p.communicate()
        print(f"Client Return Code: {p.returncode}")
        # Only print output if failed or for the first client to reduce noise
        if p.returncode != 0:
            print(f"STDOUT: {stdout.decode()}")
            print(f"STDERR: {stderr.decode()}")
        
    # Kill servers
    for p in server_procs:
        p.terminate()
        p.wait()
    
    # Collect logs (client_telemetry.jsonl is appended by clients)
    print("Trial complete.")

def main():
    # Clear old logs
    if os.path.exists("client_telemetry.jsonl"):
        os.remove("client_telemetry.jsonl")
        
    combinations = list(itertools.product(
        CHUNK_SIZES, WINDOW_SIZES, SIGNALED_RATIOS, FILE_SIZES_MB, CONCURRENCY_LEVELS
    ))
    
    # Shuffle to avoid bias in time-series if any
    random.shuffle(combinations)
    
    print(f"Starting sweep with {len(combinations)} combinations...")
    
    for chunk, window, ratio, file_mb, conc in combinations:
        # Skip invalid configs
        if ratio > window: continue
        
        run_trial(chunk, window, ratio, file_mb, conc)
        time.sleep(1) # Cooldown

    print("Sweep complete. Data saved to client_telemetry.jsonl")

if __name__ == "__main__":
    main()
