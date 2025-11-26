#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <vector>
#include <string>
#include <fstream>
#include <chrono>
#include <sstream>
#include <iomanip>
#include <unistd.h>

// Structure to hold per-chunk statistics
struct ChunkStats {
    double timestamp;
    size_t chunk_size;
    int outstanding_wrs;
    double cpu_usage;
    double rtt_estimate;
    double bw_estimate;
    size_t file_size;
    int concurrency;
    int window_size;
    int signaled_ratio;
};

class Telemetry {
public:
    Telemetry() {
        last_cpu_time_ = 0;
        last_sys_time_ = 0;
        get_cpu_times(last_cpu_time_, last_sys_time_);
    }

    // Get current CPU usage percentage (0.0 - 100.0)
    double get_cpu_usage() {
        unsigned long long current_cpu_time, current_sys_time;
        get_cpu_times(current_cpu_time, current_sys_time);

        double cpu_diff = current_cpu_time - last_cpu_time_;
        double sys_diff = current_sys_time - last_sys_time_;

        last_cpu_time_ = current_cpu_time;
        last_sys_time_ = current_sys_time;

        if (sys_diff == 0) return 0.0;
        return (cpu_diff / sys_diff) * 100.0;
    }

    void log_chunk(const ChunkStats& stats) {
        stats_buffer_.push_back(stats);
    }

    void save_to_jsonl(const std::string& filename) {
        std::ofstream outfile(filename, std::ios::app);
        if (!outfile.is_open()) return;

        for (const auto& stat : stats_buffer_) {
            outfile << "{\"timestamp\": " << std::fixed << std::setprecision(6) << stat.timestamp
                    << ", \"chunk_size\": " << stat.chunk_size
                    << ", \"outstanding_wrs\": " << stat.outstanding_wrs
                    << ", \"cpu_usage\": " << std::fixed << std::setprecision(2) << stat.cpu_usage
                    << ", \"rtt_estimate\": " << stat.rtt_estimate
                    << ", \"bw_estimate\": " << stat.bw_estimate
                    << ", \"file_size\": " << stat.file_size
                    << ", \"concurrency\": " << stat.concurrency
                    << ", \"window_size\": " << stat.window_size
                    << ", \"signaled_ratio\": " << stat.signaled_ratio
                    << "}\n";
        }
        outfile.close();
        stats_buffer_.clear();
    }

private:
    std::vector<ChunkStats> stats_buffer_;
    unsigned long long last_cpu_time_;
    unsigned long long last_sys_time_;

    // Helper to read /proc/stat for CPU usage
    void get_cpu_times(unsigned long long& cpu_time, unsigned long long& sys_time) {
        std::ifstream proc_stat("/proc/stat");
        std::string line;
        std::getline(proc_stat, line);
        
        std::istringstream iss(line);
        std::string cpu;
        unsigned long long user, nice, system, idle, iowait, irq, softirq, steal;
        iss >> cpu >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal;

        cpu_time = user + nice + system + irq + softirq + steal;
        sys_time = cpu_time + idle + iowait;
    }
};

#endif // TELEMETRY_H
