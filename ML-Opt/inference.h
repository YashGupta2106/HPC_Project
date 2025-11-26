#ifndef INFERENCE_H
#define INFERENCE_H

#include "rdma_common.h"
#include <iostream>
#include <vector>
#include <string>

// Check if we have ONNX Runtime headers available. 
// For now, we'll assume they might not be present and provide a stub if needed,
// or we can use a preprocessor definition.
// But to keep it simple for the user's request of "minimal codebase", 
// we will include the headers and expect the user to install them.
// However, to make it robust for the first compile, we can wrap it.

#ifdef HAS_ONNX_RUNTIME
#include <onnxruntime_cxx_api.h>
#endif

class OnnxInference {
public:
    OnnxInference(const std::string& model_path) : model_path_(model_path) {
#ifdef HAS_ONNX_RUNTIME
        try {
            env_ = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "RdmaAI");
            session_options_.SetIntraOpNumThreads(1);
            session_ = std::make_unique<Ort::Session>(*env_, model_path.c_str(), session_options_);
            valid_ = true;
        } catch (const std::exception& e) {
            std::cerr << "Failed to load ONNX model: " << e.what() << std::endl;
            valid_ = false;
        }
#else
        valid_ = false;
#endif
    }

    bool predict(double rtt, double cpu, double bw, size_t file_size, int concurrency, 
                 rdma_config& config) {
        if (!valid_) return false;

#ifdef HAS_ONNX_RUNTIME
        try {
            // Input tensor shape: [1, 5] -> [RTT, CPU, BW, FileSize, Concurrency]
            std::vector<int64_t> input_shape = {1, 5};
            std::vector<float> input_values = {
                (float)rtt, (float)cpu, (float)bw, (float)file_size, (float)concurrency
            };

            Ort::MemoryInfo memory_info = Ort::MemoryInfo::CreateCpu(
                OrtArenaAllocator, OrtMemTypeDefault);
            
            Ort::Value input_tensor = Ort::Value::CreateTensor<float>(
                memory_info, input_values.data(), input_values.size(), 
                input_shape.data(), input_shape.size());

            const char* input_names[] = {"float_input"};
            const char* output_names[] = {"output_label"};

            auto output_tensors = session_->Run(
                Ort::RunOptions{nullptr}, input_names, &input_tensor, 1, output_names, 1);

            float* output_arr = output_tensors[0].GetTensorMutableData<float>();
            
            // Model output: [ChunkSize, WindowSize, SignaledRatio]
            // We assume the model outputs these 3 values directly or an index.
            // For this implementation, let's assume regression output of the 3 params.
            
            config.chunk_size = (size_t)output_arr[0];
            config.window_size = (int)output_arr[1];
            config.signaled_ratio = (int)output_arr[2];

            // Safety bounds
            if (config.chunk_size < 4096) config.chunk_size = 4096;
            if (config.chunk_size > 8 * 1024 * 1024) config.chunk_size = 8 * 1024 * 1024;
            if (config.window_size < 1) config.window_size = 1;
            if (config.window_size > 512) config.window_size = 512;
            if (config.signaled_ratio < 1) config.signaled_ratio = 1;
            if (config.signaled_ratio > config.window_size) config.signaled_ratio = config.window_size;

            return true;
        } catch (const std::exception& e) {
            std::cerr << "Inference failed: " << e.what() << std::endl;
            return false;
        }
#else
        return false;
#endif
    }

private:
    std::string model_path_;
    bool valid_ = false;

#ifdef HAS_ONNX_RUNTIME
    std::unique_ptr<Ort::Env> env_;
    Ort::SessionOptions session_options_;
    std::unique_ptr<Ort::Session> session_;
#endif
};

#endif // INFERENCE_H
