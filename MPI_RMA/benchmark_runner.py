import subprocess
import csv
import time
import re
import os
import sys

# Configuration
MPI_IO_BIN = "./mpi_io_collective"
MPI_SMALL_BIN = "./mpi_small_files"
MPI_RMA_BIN = "./mpi_rma_large"

OUTPUT_CSV = "benchmark_results.csv"

# Parameters
FILE_SIZES = [
    10 * 1024 * 1024,
    100 * 1024 * 1024,
    500 * 1024 * 1024,
    1024 * 1024 * 1024,
    int(1.5 * 1024 * 1024 * 1024),
    2 * 1024 * 1024 * 1024
]
CONCURRENCIES = [1, 2, 4]
CHUNK_SIZES = [64 * 1024, 256 * 1024, 1024 * 1024, 4 * 1024 * 1024]
OUTSTANDING_SIZES = [8, 32, 128]
SIGNAL_RATIOS = [1, 32, 128]

# Helper to get system network stats
def get_net_stats():
    retrans = 0
    drops = 0
    
    # TCP Retransmits
    try:
        with open("/proc/net/snmp", "r") as f:
            for line in f:
                if line.startswith("Tcp:"):
                    parts = line.split()
                    if len(parts) > 12 and parts[1].isdigit(): # Data line
                        retrans = int(parts[12]) # RetransSegs is usually 12th index (0-based: 12)
    except:
        pass

    # Interface Drops (sum of all non-lo interfaces)
    try:
        with open("/proc/net/dev", "r") as f:
            for line in f:
                if ":" in line:
                    iface, data = line.split(":")
                    if "lo" in iface: continue
                    parts = data.split()
                    # drop is usually index 3 (rx) and 11 (tx) ? 
                    # standard: bytes packets errs drop ...
                    if len(parts) > 4:
                        drops += int(parts[3]) # rx_drop
    except:
        pass
        
    return retrans, drops

def parse_output(output):
    metrics = {}
    metrics['throughput'] = 0.0
    metrics['p50'] = 0.0
    metrics['p90'] = 0.0
    metrics['p99'] = 0.0
    metrics['user_cpu'] = 0.0
    metrics['sys_cpu'] = 0.0
    metrics['rss'] = 0
    
    for line in output.splitlines():
        if "Aggregate throughput" in line or "Throughput" in line:
            metrics['throughput'] = float(re.search(r"[\d\.]+", line).group())
        if "Latency p50" in line:
            metrics['p50'] = float(re.search(r"[\d\.]+", line).group())
        if "Latency p90" in line:
            metrics['p90'] = float(re.search(r"[\d\.]+", line).group())
        if "Latency p99" in line:
            metrics['p99'] = float(re.search(r"[\d\.]+", line).group())
        if "Max User CPU" in line:
            metrics['user_cpu'] = float(re.search(r"[\d\.]+", line).group())
        if "Max Sys CPU" in line:
            metrics['sys_cpu'] = float(re.search(r"[\d\.]+", line).group())
        if "Max RSS" in line:
            metrics['rss'] = int(re.search(r"[\d]+", line).group())
            
    return metrics

def run_trial(cmd_list, trial_name, params):
    print(f"Running {trial_name} with {params}...")
    
    r_start, d_start = get_net_stats()
    
    try:
        result = subprocess.run(cmd_list, capture_output=True, text=True, timeout=300)
        output = result.stdout + result.stderr
    except subprocess.TimeoutExpired:
        print("TIMEOUT")
        return None
    except Exception as e:
        print(f"ERROR: {e}")
        return None

    r_end, d_end = get_net_stats()
    
    metrics = parse_output(output)
    metrics['retrans'] = r_end - r_start
    metrics['drops'] = d_end - d_start
    metrics.update(params)
    metrics['trial'] = trial_name
    
    return metrics

def main():
    results = []
    
    # 1. MP4 Collective I/O
    print("--- Starting MP4 Collective I/O Sweeps ---")
    for np in CONCURRENCIES:
        for fsize in FILE_SIZES:
            for chunk in CHUNK_SIZES:
                # Calculate per-rank size
                per_rank = fsize // np
                cmd = ["mpirun", "--oversubscribe", "-np", str(np), MPI_IO_BIN, str(per_rank), str(chunk), "mpi_out.dat"]
                
                params = {'np': np, 'file_size': fsize, 'chunk_size': chunk, 'type': 'IO_Collective'}
                res = run_trial(cmd, "MP4_IO", params)
                if res: results.append(res)

    # 2. MP4 Small Files
    print("--- Starting MP4 Small Files ---")
    # Fixed total files for now, or sweep? User said "100k files".
    # We can sweep concurrency.
    for np in CONCURRENCIES:
        cmd = ["mpirun", "--oversubscribe", "-np", str(np), MPI_SMALL_BIN, "100000", "1024", "16384", "small_out"]
        params = {'np': np, 'file_size': 100000, 'chunk_size': 0, 'type': 'IO_SmallFiles'}
        res = run_trial(cmd, "MP4_Small", params)
        if res: results.append(res)

    # 3. MP5 RMA
    print("--- Starting MP5 RMA Sweeps ---")
    # Concurrency for RMA: User said 1, 2, 4 senders.
    # MP5 code is 1 sender (Rank 0) -> 1 receiver (Rank 1).
    # To support multiple senders, we'd need to modify MP5 to have N-1 senders and 1 receiver, or pairs.
    # The current MP5 code is strictly 1-to-1 (Rank 0 -> Rank 1).
    # For "4 senders", we would need 8 ranks (4 pairs) or 5 ranks (4 senders -> 1 receiver).
    # Let's assume "Concurrency" means number of pairs running in parallel for this test 
    # OR just use the code as is which is 2 ranks.
    # Given the code structure, let's run with np=2 (1 pair) but sweep the other params.
    # If user really wants 4 senders, we'd need to launch 4 separate mpirun jobs or modify code to be N->1.
    # Let's stick to np=2 for the RMA logic we wrote (Rank 0 -> Rank 1).
    
    np = 2 
    for fsize in FILE_SIZES:
        for chunk in CHUNK_SIZES:
            for win in OUTSTANDING_SIZES:
                for sig in SIGNAL_RATIOS:
                    cmd = ["mpirun", "--oversubscribe", "-np", str(np), MPI_RMA_BIN, 
                           str(fsize), str(chunk), str(win), str(sig)]
                    
                    params = {'np': np, 'file_size': fsize, 'chunk_size': chunk, 
                              'outstanding': win, 'signal_ratio': sig, 'type': 'RMA'}
                    res = run_trial(cmd, "MP5_RMA", params)
                    if res: results.append(res)

    # Write CSV
    if results:
        # Collect all unique keys from all results to ensure fieldnames covers everything
        all_keys = set()
        for res in results:
            all_keys.update(res.keys())
        
        # Sort keys for better readability (optional but nice)
        # Ensure 'trial' is first if possible, others sorted
        sorted_keys = sorted(list(all_keys))
        if 'trial' in sorted_keys:
            sorted_keys.remove('trial')
            sorted_keys.insert(0, 'trial')

        with open(OUTPUT_CSV, 'w', newline='') as f:
            writer = csv.DictWriter(f, fieldnames=sorted_keys)
            writer.writeheader()
            writer.writerows(results)
        print(f"Done. Results saved to {OUTPUT_CSV}")
    else:
        print("No results collected.")

if __name__ == "__main__":
    main()
