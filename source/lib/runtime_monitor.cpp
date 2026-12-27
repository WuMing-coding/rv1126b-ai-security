#include "runtime_monitor.h"

#include "stream_loader.h"
#include "streaming_manager.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

namespace {

std::optional<std::string> readText(const std::string& path)
{
    std::ifstream input(path);
    std::string value;
    if (!input || !std::getline(input, value))
        return std::nullopt;
    return value;
}

std::string lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

struct Temperatures {
    std::optional<double> cpu;
    std::optional<double> npu;
};

Temperatures readTemperatures()
{
    Temperatures result;
    for (int i = 0; i < 32; ++i) {
        const std::string base = "/sys/class/thermal/thermal_zone" + std::to_string(i) + "/";
        auto type = readText(base + "type");
        auto raw_temp = readText(base + "temp");
        if (!type || !raw_temp)
            continue;
        try {
            double temp = std::stod(*raw_temp);
            if (temp > 1000.0)
                temp /= 1000.0;
            const std::string name = lower(*type);
            std::optional<double>* target = nullptr;
            if (name.find("npu") != std::string::npos) {
                target = &result.npu;
            } else if (name.find("cpu") != std::string::npos ||
                       name.find("soc") != std::string::npos ||
                       name.find("core") != std::string::npos ||
                       name.find("center") != std::string::npos) {
                target = &result.cpu;
            }
            if (!target)
                continue;
            if (!*target || temp > **target)
                *target = temp;
        } catch (const std::exception&) {
        }
    }
    return result;
}

std::optional<uint64_t> readMemoryKb(const std::string& path, const std::string& key)
{
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind(key, 0) != 0)
            continue;
        std::istringstream values(line.substr(key.size()));
        uint64_t kb = 0;
        if (values >> kb)
            return kb;
    }
    return std::nullopt;
}

std::string formatOptional(double value, const char* suffix)
{
    std::ostringstream output;
    output << std::fixed << std::setprecision(1) << value << suffix;
    return output.str();
}

std::string sanitizeLoad(std::string value)
{
    for (char& c : value) {
        if (c == '\t' || c == '\r' || c == '\n')
            c = ' ';
    }
    while (value.find("  ") != std::string::npos)
        value.replace(value.find("  "), 2, " ");
    return value;
}

const char* safetyLevelName(SafetyLevel level)
{
    switch (level) {
    case SafetyLevel::Normal: return "normal";
    case SafetyLevel::Warm: return "warm";
    case SafetyLevel::Hot: return "hot";
    case SafetyLevel::Emergency: return "emergency";
    }
    return "unknown";
}

} // namespace

void InferenceMetrics::record(uint64_t latency_us)
{
    frames.fetch_add(1, std::memory_order_relaxed);
    total_latency_us.fetch_add(latency_us, std::memory_order_relaxed);
    uint64_t current = max_latency_us.load(std::memory_order_relaxed);
    while (latency_us > current &&
           !max_latency_us.compare_exchange_weak(current, latency_us, std::memory_order_relaxed)) {
    }
}

void StageMetric::record(uint64_t elapsed_us)
{
    samples.fetch_add(1, std::memory_order_relaxed);
    total_us.fetch_add(elapsed_us, std::memory_order_relaxed);
    uint64_t current = max_us.load(std::memory_order_relaxed);
    while (elapsed_us > current &&
           !max_us.compare_exchange_weak(current, elapsed_us, std::memory_order_relaxed)) {
    }
}

RuntimeMonitor::RuntimeMonitor(
    StreamLoaderManager& loader_manager,
    StreamingManager& streaming_manager,
    std::array<InferenceMetrics, kMaxMonitoredStreams>& inference_metrics,
    StageMetrics& stage_metrics,
    int stream_count,
    RuntimeSafetyState& safety_state,
    std::atomic<bool>& app_stop,
    RuntimeSafetyConfig safety_config,
    std::chrono::seconds interval)
    : loader_manager_(loader_manager),
      streaming_manager_(streaming_manager),
      inference_metrics_(inference_metrics),
      stage_metrics_(stage_metrics),
      stream_count_(std::clamp(stream_count, 0, static_cast<int>(kMaxMonitoredStreams))),
      safety_state_(safety_state),
      app_stop_(app_stop),
      safety_config_(safety_config),
      interval_(interval),
      previous_cpu_time_(std::clock())
{
    safety_state_.output_fps.store(safety_config_.normal_output_fps, std::memory_order_relaxed);
    for (int i = 0; i < stream_count_; ++i) {
        if (i < static_cast<int>(loader_manager_.stream_loaders.size()) &&
            loader_manager_.stream_loaders[i]) {
            previous_decoded_[i] = loader_manager_.stream_loaders[i]->buffer.decoded_frames.load(
                std::memory_order_relaxed);
        }
        previous_inferred_[i] = inference_metrics_[i].frames.load(std::memory_order_relaxed);
        previous_latency_us_[i] = inference_metrics_[i].total_latency_us.load(std::memory_order_relaxed);
        inference_metrics_[i].max_latency_us.store(0, std::memory_order_relaxed);
    }
    previous_sent_ = streaming_manager_.getStats().frames_sent;
    previous_stage_samples_ = {
        stage_metrics_.nv12_to_bgr.samples.load(std::memory_order_relaxed),
        stage_metrics_.resize.samples.load(std::memory_order_relaxed),
        stage_metrics_.bgr_to_i420.samples.load(std::memory_order_relaxed),
        stage_metrics_.mpp_encode.samples.load(std::memory_order_relaxed),
        stage_metrics_.rtmp_send.samples.load(std::memory_order_relaxed)};
    previous_stage_total_us_ = {
        stage_metrics_.nv12_to_bgr.total_us.load(std::memory_order_relaxed),
        stage_metrics_.resize.total_us.load(std::memory_order_relaxed),
        stage_metrics_.bgr_to_i420.total_us.load(std::memory_order_relaxed),
        stage_metrics_.mpp_encode.total_us.load(std::memory_order_relaxed),
        stage_metrics_.rtmp_send.total_us.load(std::memory_order_relaxed)};
}

void RuntimeMonitor::applySafetyPolicy(const std::optional<double>& hottest_temp,
                                       const std::optional<uint64_t>& available_kb)
{
    const double available_mib = available_kb ? *available_kb / 1024.0 : 1e9;
    const bool stop_for_temp = hottest_temp && *hottest_temp >= safety_config_.stop_temp_c;
    const bool stop_for_memory = available_kb && available_mib <= safety_config_.stop_memory_mib;
    SafetyLevel next = safety_state_.level.load(std::memory_order_relaxed);

    if (stop_for_temp || stop_for_memory) {
        next = SafetyLevel::Emergency;
    } else if ((hottest_temp && *hottest_temp >= safety_config_.hot_temp_c) ||
               (available_kb && available_mib <= safety_config_.low_memory_mib)) {
        next = SafetyLevel::Hot;
    } else if (hottest_temp && *hottest_temp >= safety_config_.warm_temp_c) {
        next = SafetyLevel::Warm;
    } else {
        // Hysteresis prevents rapid mode changes around a threshold.
        if (next == SafetyLevel::Hot &&
            ((hottest_temp && *hottest_temp >= safety_config_.hot_temp_c - 3.0) ||
             (available_kb && available_mib <= safety_config_.low_memory_mib + 32.0))) {
            next = SafetyLevel::Hot;
        } else if (next == SafetyLevel::Warm && hottest_temp &&
                   *hottest_temp >= safety_config_.warm_temp_c - 3.0) {
            next = SafetyLevel::Warm;
        } else {
            next = SafetyLevel::Normal;
        }
    }

    const SafetyLevel previous = safety_state_.level.exchange(next, std::memory_order_relaxed);
    if (next == SafetyLevel::Normal) {
        safety_state_.output_fps.store(safety_config_.normal_output_fps, std::memory_order_relaxed);
        safety_state_.inference_delay_ms.store(0, std::memory_order_relaxed);
    } else if (next == SafetyLevel::Warm) {
        safety_state_.output_fps.store(safety_config_.warm_output_fps, std::memory_order_relaxed);
        safety_state_.inference_delay_ms.store(safety_config_.warm_inference_delay_ms,
                                               std::memory_order_relaxed);
    } else {
        safety_state_.output_fps.store(safety_config_.hot_output_fps, std::memory_order_relaxed);
        safety_state_.inference_delay_ms.store(safety_config_.hot_inference_delay_ms,
                                               std::memory_order_relaxed);
    }

    if (next != previous) {
        std::cerr << "[safety] state " << safetyLevelName(previous) << " -> "
                  << safetyLevelName(next) << ", output_fps="
                  << safety_state_.output_fps.load(std::memory_order_relaxed)
                  << ", inference_delay_ms="
                  << safety_state_.inference_delay_ms.load(std::memory_order_relaxed)
                  << std::endl;
    }
    if (next == SafetyLevel::Emergency) {
        std::cerr << "[safety] emergency threshold reached; stopping cleanly before the kernel critical trip"
                  << std::endl;
        app_stop_.store(true, std::memory_order_relaxed);
    }
}

RuntimeMonitor::~RuntimeMonitor()
{
    stop();
}

void RuntimeMonitor::start()
{
    if (worker_.joinable())
        return;
    stop_requested_.store(false, std::memory_order_relaxed);
    worker_ = std::thread(&RuntimeMonitor::run, this);
}

void RuntimeMonitor::stop()
{
    stop_requested_.store(true, std::memory_order_relaxed);
    wait_cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
}

void RuntimeMonitor::run()
{
    auto previous_time = std::chrono::steady_clock::now();
    while (!stop_requested_.load(std::memory_order_relaxed)) {
        std::unique_lock<std::mutex> lock(wait_mutex_);
        if (wait_cv_.wait_for(lock, interval_, [this] {
                return stop_requested_.load(std::memory_order_relaxed);
            }))
            break;
        lock.unlock();

        const auto now = std::chrono::steady_clock::now();
        const double elapsed = std::chrono::duration<double>(now - previous_time).count();
        previous_time = now;
        if (elapsed > 0.0)
            printSnapshot(elapsed);
    }
}

void RuntimeMonitor::printSnapshot(double elapsed_seconds)
{
    for (int i = 0; i < stream_count_; ++i) {
        if (i >= static_cast<int>(loader_manager_.stream_loaders.size()) ||
            !loader_manager_.stream_loaders[i])
            continue;

        const uint64_t decoded = loader_manager_.stream_loaders[i]->buffer.decoded_frames.load(
            std::memory_order_relaxed);
        const uint64_t inferred = inference_metrics_[i].frames.load(std::memory_order_relaxed);
        const uint64_t latency = inference_metrics_[i].total_latency_us.load(std::memory_order_relaxed);
        const uint64_t max_latency = inference_metrics_[i].max_latency_us.exchange(0, std::memory_order_relaxed);
        const uint64_t infer_delta = inferred - previous_inferred_[i];
        const uint64_t latency_delta = latency - previous_latency_us_[i];

        std::ostringstream line;
        line << std::fixed << std::setprecision(1)
             << "[monitor] stream=" << i
             << " decode=" << (decoded - previous_decoded_[i]) / elapsed_seconds << " fps"
             << " infer=" << infer_delta / elapsed_seconds << " fps"
             << " infer_avg=" << (infer_delta ? latency_delta / (infer_delta * 1000.0) : 0.0) << " ms"
             << " infer_max=" << max_latency / 1000.0 << " ms";
        std::cout << line.str() << std::endl;

        previous_decoded_[i] = decoded;
        previous_inferred_[i] = inferred;
        previous_latency_us_[i] = latency;
    }

    const auto stream_stats = streaming_manager_.getStats();
    std::ostringstream output;
    output << std::fixed << std::setprecision(1)
           << "[monitor] output encode=" << (stream_stats.frames_sent - previous_sent_) / elapsed_seconds
           << " fps sent=" << stream_stats.frames_sent
           << " queue_dropped=" << stream_stats.frames_dropped
           << " encode_failed=" << stream_stats.frames_failed
           << " output_disabled=" << stream_stats.frames_not_attempted
           << " queue=" << stream_stats.queue_depth;
    std::cout << output.str() << std::endl;
    previous_sent_ = stream_stats.frames_sent;

    const std::array<StageMetric*, 5> stages = {
        &stage_metrics_.nv12_to_bgr, &stage_metrics_.resize,
        &stage_metrics_.bgr_to_i420, &stage_metrics_.mpp_encode,
        &stage_metrics_.rtmp_send};
    const char* stage_names[] = {"nv12_bgr", "resize", "bgr_i420", "mpp_encode", "rtmp_send"};
    std::ostringstream stage_line;
    stage_line << "[monitor] stages";
    for (std::size_t i = 0; i < stages.size(); ++i) {
        const uint64_t samples = stages[i]->samples.load(std::memory_order_relaxed);
        const uint64_t total_us = stages[i]->total_us.load(std::memory_order_relaxed);
        const uint64_t count_delta = samples - previous_stage_samples_[i];
        const uint64_t total_delta = total_us - previous_stage_total_us_[i];
        const uint64_t max_us = stages[i]->max_us.exchange(0, std::memory_order_relaxed);
        stage_line << " " << stage_names[i] << "="
                   << std::fixed << std::setprecision(2)
                   << (count_delta ? total_delta / (count_delta * 1000.0) : 0.0)
                   << "/" << max_us / 1000.0 << "ms";
        previous_stage_samples_[i] = samples;
        previous_stage_total_us_[i] = total_us;
    }
    std::cout << stage_line.str() << std::endl;

    const std::clock_t cpu_now = std::clock();
    const double cpu_percent = 100.0 * static_cast<double>(cpu_now - previous_cpu_time_) /
                               (CLOCKS_PER_SEC * elapsed_seconds);
    previous_cpu_time_ = cpu_now;
    const auto rss_kb = readMemoryKb("/proc/self/status", "VmRSS:");
    const auto available_kb = readMemoryKb("/proc/meminfo", "MemAvailable:");
    const Temperatures temps = readTemperatures();
    const auto npu_load = readText("/sys/kernel/debug/rknpu/load");
    std::optional<double> hottest_temp;
    if (temps.cpu)
        hottest_temp = temps.cpu;
    if (temps.npu && (!hottest_temp || *temps.npu > *hottest_temp))
        hottest_temp = temps.npu;
    applySafetyPolicy(hottest_temp, available_kb);

    std::ostringstream system;
    system << std::fixed << std::setprecision(1)
           << "[monitor] system cpu=" << cpu_percent << "%"
           << " rss=" << (rss_kb ? formatOptional(*rss_kb / 1024.0, " MiB") : "n/a")
           << " mem_available=" << (available_kb ? formatOptional(*available_kb / 1024.0, " MiB") : "n/a")
           << " cpu_temp=" << (temps.cpu ? formatOptional(*temps.cpu, " C") : "n/a")
           << " npu_temp=" << (temps.npu ? formatOptional(*temps.npu, " C") : "n/a")
           << " npu_load=" << (npu_load ? sanitizeLoad(*npu_load) : "n/a")
           << " safety=" << safetyLevelName(safety_state_.level.load(std::memory_order_relaxed));
    std::cout << system.str() << std::endl;
}
