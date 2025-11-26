import pandas as pd
import numpy as np
from sklearn.model_selection import train_test_split
from sklearn.tree import DecisionTreeRegressor
from sklearn.multioutput import MultiOutputRegressor
from sklearn.pipeline import Pipeline
from sklearn.preprocessing import StandardScaler
import skl2onnx
from skl2onnx.common.data_types import FloatTensorType
import json



def train():    
    # Real Training Logic
    print("Loading data in chunks...")
    
    chunk_size = 100000
    aggregated_chunks = []
    
    # Process file line-by-line to handle potential corruption from concurrent writes
    current_chunk = []
    
    try:
        with open("client_telemetry.jsonl", "r") as f:
            for line_num, line in enumerate(f):
                if line_num % 100000 == 0:
                    print(f"Processing line {line_num}...")
                
                try:
                    # Skip empty lines or obviously bad lines
                    if not line.strip(): continue
                    
                    data = json.loads(line)
                    current_chunk.append(data)
                except json.JSONDecodeError:
                    # Skip malformed lines
                    continue
                    
                if len(current_chunk) >= chunk_size:
                    # Process this batch
                    df_chunk = pd.DataFrame(current_chunk)
                    current_chunk = [] # Clear memory
                    
                    # Group by configuration and environment for this chunk
                    chunk_agg = df_chunk.groupby(['chunk_size', 'window_size', 'signaled_ratio', 'file_size', 'concurrency']).agg({
                        'timestamp': ['min', 'max'],
                        'rtt_estimate': ['sum', 'count'],
                        'cpu_usage': ['sum', 'count'],
                        'bw_estimate': ['sum', 'count']
                    }).reset_index()
                    
                    aggregated_chunks.append(chunk_agg)
        
        # Process remaining items
        if current_chunk:
            df_chunk = pd.DataFrame(current_chunk)
            chunk_agg = df_chunk.groupby(['chunk_size', 'window_size', 'signaled_ratio', 'file_size', 'concurrency']).agg({
                'timestamp': ['min', 'max'],
                'rtt_estimate': ['sum', 'count'],
                'cpu_usage': ['sum', 'count'],
                'bw_estimate': ['sum', 'count']
            }).reset_index()
            aggregated_chunks.append(chunk_agg)
            
    except Exception as e:
        print(f"Error reading file: {e}")
        # Continue with whatever data we have
        pass

    if not aggregated_chunks:
        print("No data found!")
        return

    print("Combining chunks...")
    # Concatenate all partial aggregations
    all_agg = pd.concat(aggregated_chunks)
    
    # Fix column names after aggregation (multi-level index)
    # The columns will look like ('rtt_estimate', 'sum'), etc.
    # We need to flatten them to re-aggregate
    
    # Helper to flatten columns
    flat_cols = []
    for col in all_agg.columns.values:
        if isinstance(col, tuple):
            if col[1] == '': flat_cols.append(col[0])
            else: flat_cols.append(f"{col[0]}_{col[1]}")
        else:
            flat_cols.append(col)
    all_agg.columns = flat_cols

    # Final Aggregation across all chunks
    # We need to sum the sums and counts, and find global min/max
    final_grouped = all_agg.groupby(['chunk_size', 'window_size', 'signaled_ratio', 'file_size', 'concurrency']).agg({
        'timestamp_min': 'min',
        'timestamp_max': 'max',
        'rtt_estimate_sum': 'sum',
        'rtt_estimate_count': 'sum',
        'cpu_usage_sum': 'sum',
        'cpu_usage_count': 'sum',
        'bw_estimate_sum': 'sum',
        'bw_estimate_count': 'sum'
    }).reset_index()
    
    # Calculate means
    final_grouped['rtt_estimate'] = final_grouped['rtt_estimate_sum'] / final_grouped['rtt_estimate_count']
    final_grouped['cpu_usage'] = final_grouped['cpu_usage_sum'] / final_grouped['cpu_usage_count']
    final_grouped['bw_estimate'] = final_grouped['bw_estimate_sum'] / final_grouped['bw_estimate_count']
    
    # Calculate Throughput
    final_grouped['duration'] = final_grouped['timestamp_max'] - final_grouped['timestamp_min']
    final_grouped['duration'] = final_grouped['duration'].apply(lambda x: max(x, 0.001))
    final_grouped['throughput'] = final_grouped['file_size'] / final_grouped['duration']
    
    grouped = final_grouped
    print(f"Found {len(grouped)} unique trials.")
    
    # 2. Find BEST configuration for each Environment
    # We want to map Environment -> Best Config
    # Environment = FileSize + Concurrency + Network Conditions (RTT) + System Load (CPU)
    
    # Create buckets for continuous variables to define "environments"
    # RTT Buckets: 0, 0.1, 0.5, 1.0, 5.0, 10.0+ ms
    grouped['rtt_bucket'] = pd.cut(grouped['rtt_estimate'], 
                                 bins=[-1, 0.05, 0.1, 0.5, 1.0, 5.0, 1000], 
                                 labels=[0, 1, 2, 3, 4, 5])
                                 
    # CPU Buckets: 0-20, 20-40, 40-60, 60-80, 80-100
    grouped['cpu_bucket'] = pd.cut(grouped['cpu_usage'], 
                                 bins=[-1, 20, 40, 60, 80, 101], 
                                 labels=[0, 1, 2, 3, 4])

    best_configs = []
    # Group by all environmental factors
    env_cols = ['file_size', 'concurrency', 'rtt_bucket', 'cpu_bucket']
    
    for env, group in grouped.groupby(env_cols):
        if group.empty: continue
        
        # Find row with max throughput
        best_row = group.loc[group['throughput'].idxmax()]
        best_configs.append(best_row)
        
    best_df = pd.DataFrame(best_configs)
    print(f"Selected {len(best_df)} best configurations for training (after RTT/CPU bucketing).")
    
    if best_df.empty:
        print("Not enough data to train.")
        return

    # 3. Train Model
    # Features: FileSize, Concurrency, RTT, CPU
    X = best_df[['rtt_estimate', 'cpu_usage', 'bw_estimate', 'file_size', 'concurrency']]
    # Targets: Chunk, Window, Ratio
    y = best_df[['chunk_size', 'window_size', 'signaled_ratio']]
    
    print("Training Decision Tree...")
    # We use a simple Decision Tree as requested
    model = MultiOutputRegressor(DecisionTreeRegressor(max_depth=5))
    model.fit(X, y)
    
    print("Converting to ONNX...")
    initial_type = [('float_input', FloatTensorType([None, 5]))]
    # Target opset 12 for compatibility with older runtimes or specific IR versions
    onnx_model = skl2onnx.convert_sklearn(model, initial_types=initial_type, target_opset=12)
    
    # Rename output to 'output_label' to match C++ code
    # We must rename both the graph output and the node producing it
    old_output_name = onnx_model.graph.output[0].name
    
    # 1. Update the node producing this output
    for node in onnx_model.graph.node:
        for i, output in enumerate(node.output):
            if output == old_output_name:
                node.output[i] = 'output_label'
    
    # 2. Update the graph output declaration
    onnx_model.graph.output[0].name = 'output_label'
    
    with open("model.onnx", "wb") as f:
        f.write(onnx_model.SerializeToString())
        
    print("Model saved to model.onnx")

if __name__ == "__main__":
    train()
