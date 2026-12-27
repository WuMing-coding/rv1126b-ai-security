#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <ctime>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>

class StreamLoaderManager;
class StreamingManager;
struct StageMetrics;

constexpr std::size_t kMaxMonitoredStreams = 6;

struct InferenceMetrics {
    std::atomic<uint64_t> frames{0};
    std::atomic<uint64_t> total_latency_us{0};
    std::atomic<uint64_t> max_latency_us{0};

    void record(uint64_t latency_us);
};

struct StageMetric {
    std::atomic<uint64_t> samples{0};
    std::atomic<uint64_t> total_us{0};
    std::atomic<uint64_t> max_us{0};
    void record(uint64_t elapsed_us);
};

struct StageMetrics {
    StageMetric nv12_to_bgr;
    StageMetric resize;
    StageMetric bgr_to_i420;
    StageMetric mpp_encode;
    StageMetric rtmp_send;
};

extern StageMetrics g_stage_metrics;

enum class SafetyLevel : int {
    Normal = 0,
    Warm = 1,
    Hot = 2,
    Emergency = 3,
};

struct RuntimeSafetyConfig {
    double warm_temp_c = 78.0;
    double hot_temp_c = 83.0;
    double stop_temp_c = 92.0;
    uint64_t low_memory_mib = 128;
    uint64_t stop_memory_mib = 64;
    int normal_output_fps = 24;
    int warm_output_fps = 20;
    int hot_output_fps = 15;
    int warm_inference_delay_ms = 2;
    int hot_inference_delay_ms = 8;
};

struct RuntimeSafetyState {
    std::atomic<SafetyLevel> level{SafetyLevel::Normal};
    std::atomic<int> output_fps{24};
    std::atomic<int> inference_delay_ms{0};
};

class RuntimeMonitor {
public:
    RuntimeMonitor(StreamLoaderManager& loader_manager,
                   StreamingManager& streaming_manager,
                   std::array<InferenceMetrics, kMaxMonitoredStreams>& inference_metrics,
                   StageMetrics& stage_metrics,
                   int stream_count,
                   RuntimeSafetyState& safety_state,
                   std::atomic<bool>& app_stop,
                   RuntimeSafetyConfig safety_config = {},
                   std::chrono::seconds interval = std::chrono::seconds(2));
    ~RuntimeMonitor();

    void start();
    void stop();

private:
    void run();
    void printSnapshot(double elapsed_seconds);
    void applySafetyPolicy(const std::optional<double>& hottest_temp,
                           const std::optional<uint64_t>& available_kb);

    StreamLoaderManager& loader_manager_;
    StreamingManager& streaming_manager_;
    std::array<InferenceMetrics, kMaxMonitoredStreams>& inference_metrics_;
    StageMetrics& stage_metrics_;
    int stream_count_;
    RuntimeSafetyState& safety_state_;
    std::atomic<bool>& app_stop_;
    RuntimeSafetyConfig safety_config_;
    std::chrono::seconds interval_;
    std::atomic<bool> stop_requested_{false};
    std::thread worker_;
    std::mutex wait_mutex_;
    std::condition_variable wait_cv_;
    std::array<uint64_t, kMaxMonitoredStreams> previous_decoded_{};
    std::array<uint64_t, kMaxMonitoredStreams> previous_inferred_{};
    std::array<uint64_t, kMaxMonitoredStreams> previous_latency_us_{};
    uint64_t previous_sent_ = 0;
    std::array<uint64_t, 5> previous_stage_samples_{};
    std::array<uint64_t, 5> previous_stage_total_us_{};
    std::clock_t previous_cpu_time_ = 0;
};
