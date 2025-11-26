import subprocess
import itertools
import time
import csv
import re
import os
import signal
import json

# ================= CONFIGURATION =================
TARGET_IP = "127.0.0.1"
PORT = 5000
CLIENT_BIN = "./client"

# --- FIXED PARAMETERS FOR EVALUATION ---
KB = 1024
MB = 1024 * 1024
GB = 1024 * 1024 * 1024

# 1. Variables to Iterate
FILE_SIZES = [10*MB, 100*MB, 500*MB, 1*GB, int(1.5*GB), 2*GB]
CHUNK_SIZES = [64*KB, 256*KB, 1*MB, 4*MB]

# 2. Fixed Constants
WINDOW_SIZES = [8]      # Fixed as requested
SIGNALED_RATIOS = [1]   # Must be 1 for Window=8 to avoid deadlocks
CONCURRENCY_LEVELS = [1]# Baseline

CSV_FILE = "final_eval_results.csv"

# ================= METRIC HELPERS =================
def get_net_stats():
    retrans, drops = 0, 0
    try:
        with open("/proc/net/snmp", "r") as f:
            for line in f:
                if line.startswith("Tcp:"):
                    parts = line.split()
                    if len(parts) > 12: retrans = int(parts[12])
    except: pass
    try:
        with open("/proc/net/dev", "r") as f:
            for line in f:
                if ":" in line:
                    parts = line.split(":")[1].split()
                    if len(parts) >= 4: drops += int(parts[3])
    except: pass
    return retrans, drops

def parse_pidstat(proc):
    stdout, _ = proc.communicate()
    c_cpu, s_cpu = 0.0, 0.0
    for line in stdout.splitlines():
        if "Average:" in line:
            parts = line.split()
            try:
                val = float(parts[3]) + float(parts[4]) # usr + sys
                if "client" in parts[-1]: c_cpu += val
                elif "server" in parts[-1]: s_cpu += val
            except: pass
    return round(c_cpu, 2), round(s_cpu, 2)

# ================= MAIN LOOP =================
def run_experiment():
    fields = ["total_size_mb", "chunk_size_kb", "throughput_mbps", "time_sec", 
              "p50_ms", "p99_ms", "client_cpu", "server_cpu", "retrans", "drops"]
    
    if not os.path.exists(CSV_FILE):
        with open(CSV_FILE, 'w', newline='') as f:
            csv.DictWriter(f, fieldnames=fields).writeheader()

    combinations = list(itertools.product(FILE_SIZES, CHUNK_SIZES, WINDOW_SIZES, SIGNALED_RATIOS, CONCURRENCY_LEVELS))
    
    print(f"Starting Evaluation: {len(combinations)} trials")

    for i, (f_size, chunk, win, sig, conc) in enumerate(combinations):
        print(f"[{i+1}/{len(combinations)}] Size={f_size/MB:.0f}MB Chunk={chunk/KB:.0f}KB")

        r_start, d_start = get_net_stats()
        pidstat = subprocess.Popen(["pidstat", "-u", "-C", "client|server", "1"], stdout=subprocess.PIPE, text=True)

        cmd = [CLIENT_BIN, TARGET_IP, str(PORT), str(f_size), str(chunk), str(win), str(sig)]
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True)
        
        stdout, _ = p.communicate()
        pidstat.send_signal(signal.SIGINT)
        
        c_cpu, s_cpu = parse_pidstat(pidstat)
        r_end, d_end = get_net_stats()

        match = re.search(r'\{.*\}', stdout)
        if match:
            data = json.loads(match.group(0))
            row = {
                "total_size_mb": int(f_size/MB),
                "chunk_size_kb": int(chunk/KB),
                "throughput_mbps": round(data['throughput_mbps'], 2),
                "time_sec": round(data['time_sec'], 4),
                "p50_ms": round(data['p50_latency_ms'], 3),
                "p99_ms": round(data['p99_latency_ms'], 3),
                "client_cpu": c_cpu,
                "server_cpu": s_cpu,
                "retrans": r_end - r_start,
                "drops": d_end - d_start
            }
            with open(CSV_FILE, 'a', newline='') as f:
                writer = csv.DictWriter(f, fieldnames=fields)
                writer.writerow(row)
        else:
            print("  Error: No data received")

if __name__ == "__main__":
    run_experiment()