#include <iostream>
#include <array>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include "stream_loader.h"
#include "rknnPool.hpp"
#include "streaming_manager.h"
#include "runtime_monitor.h"
#include "detection_fusion_manager.h"

StreamLoaderManager &manager = StreamLoaderManager::getInstance();
vector<rknn_lite *> rk_pool;
std::array<std::string, kMaxMonitoredStreams> configured_stream_urls;

struct StreamDetectionState {
    std::mutex mutex;
    std::vector<FusedDetection> detections;
    int source_width = 0;
    int source_height = 0;
};

std::array<StreamDetectionState, kMaxMonitoredStreams> detection_states;

// 推流管理器
StreamingManager streaming_manager;

// 检测融合管理器
DetectionFusionManager fusion_manager;

std::atomic<bool> app_stop{false};
std::array<InferenceMetrics, kMaxMonitoredStreams> inference_metrics;
StageMetrics g_stage_metrics;
RuntimeSafetyState safety_state;

void handle_signal(int)
{
    app_stop.store(true, std::memory_order_relaxed);
}

bool validateModelTarget(const std::string &path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "Cannot open model: " << path << std::endl;
        return false;
    }
    const std::string contents((std::istreambuf_iterator<char>(input)),
                               std::istreambuf_iterator<char>());
    if (contents.find("rk3588") != std::string::npos) {
        std::cerr << "Model was compiled for RK3588, not RV1126B: " << path << std::endl;
        return false;
    }
    if (contents.find("rv1126b") == std::string::npos) {
        std::cerr << "Warning: RV1126B target tag was not found in " << path
                  << "; RKNN runtime will perform the final compatibility check" << std::endl;
    }
    return true;
}

// 获取最新 BGR 帧。转换结果按 frame_sequence 缓存，避免推理和拼图各做一次颜色转换。
bool getLatestBgrFrame(StreamLoader *loader, cv::Mat &bgr,
                       int &frame_width, int &frame_height,
                       uint64_t *sequence = nullptr)
{
    if (!loader)
        return false;

    std::lock_guard<std::mutex> lock(loader->buffer.mtx);
    if (loader->buffer.img.empty() || loader->buffer.frame_width <= 0 ||
        loader->buffer.frame_height <= 0)
        return false;

    const uint64_t current_sequence = loader->buffer.frame_sequence;
    if (loader->buffer.bgr_sequence != current_sequence ||
        loader->buffer.bgr_img.empty()) {
        const auto conversion_start = std::chrono::steady_clock::now();
        cv::cvtColor(loader->buffer.img, loader->buffer.bgr_img,
                     cv::COLOR_YUV2BGR_NV12);
        g_stage_metrics.nv12_to_bgr.record(static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - conversion_start).count()));
        loader->buffer.bgr_sequence = current_sequence;
    }

    bgr = loader->buffer.bgr_img;
    frame_width = loader->buffer.frame_width;
    frame_height = loader->buffer.frame_height;
    if (sequence)
        *sequence = current_sequence;
    return !bgr.empty();
}

void combineImage(StreamLoaderManager &manager)
{
    const int output_height = manager.num_stream > 4 ? 1080 : 720;
    auto last_frame_time = std::chrono::steady_clock::now();
    
    while (!app_stop.load(std::memory_order_relaxed))
    {
        const int target_fps = std::max(1, safety_state.output_fps.load(std::memory_order_relaxed));
        const int frame_interval_ms = std::max(1, 1000 / target_fps);
        auto current_time = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(current_time - last_frame_time).count();
        
        // 控制帧率：如果还没到时间，等待
        if (elapsed < frame_interval_ms) {
            std::this_thread::sleep_for(std::chrono::milliseconds(frame_interval_ms - elapsed));
            current_time = std::chrono::steady_clock::now();
        }
        last_frame_time = current_time;
        
        cv::Mat combinedImage(output_height, 1280, CV_8UC3, cv::Scalar(0, 0, 0));
        bool has_frame = false;
        const int tile_w = 640, tile_h = 360;

        for (int i = 0; i < manager.num_stream; ++i)
        {
            cv::Mat local_img;
            int source_width = 0;
            int source_height = 0;
            if (!getLatestBgrFrame(manager.stream_loaders[i], local_img,
                                   source_width, source_height))
                continue;

            int row = i / 2, col = i % 2;
            int x = col * tile_w, y = row * tile_h;
            cv::Mat tile = combinedImage(cv::Rect(x, y, tile_w, tile_h));
            if (local_img.empty() || source_width <= 0 || source_height <= 0)
                continue;
            if (local_img.cols == tile_w && local_img.rows == tile_h) {
                // 常见的 640x360 源无需插值，直接复制到拼图 ROI。
                local_img.copyTo(tile);
            } else {
                cv::resize(local_img, tile, cv::Size(tile_w, tile_h),
                           0.0, 0.0, cv::INTER_LINEAR);
            }

            std::vector<FusedDetection> scaled_detections;
            {
                std::lock_guard<std::mutex> lock(detection_states[i].mutex);
                scaled_detections = detection_states[i].detections;
                if (detection_states[i].source_width > 0)
                    source_width = detection_states[i].source_width;
                if (detection_states[i].source_height > 0)
                    source_height = detection_states[i].source_height;
            }
            const float scale_x = source_width > 0 ? tile_w / static_cast<float>(source_width) : 1.0f;
            const float scale_y = source_height > 0 ? tile_h / static_cast<float>(source_height) : 1.0f;
            for (auto &detection : scaled_detections) {
                detection.bbox.x *= scale_x;
                detection.bbox.y *= scale_y;
                detection.bbox.width *= scale_x;
                detection.bbox.height *= scale_y;
            }
            fusion_manager.drawFusedDetections(tile, scaled_detections);
            has_frame = true;
        }

        if (!has_frame)
            continue;

        StreamingData stream_data;
        stream_data.stream_id = 0;
        stream_data.frame = std::move(combinedImage);
        stream_data.timestamp = std::chrono::system_clock::now();
        // 初始化检测结果（如果需要绘制检测结果，需要从推理结果中获取）
        memset(&stream_data.person_results, 0, sizeof(detect_result_group_t));
        memset(&stream_data.helmet_results, 0, sizeof(detect_result_group_t));
        memset(&stream_data.tired_results, 0, sizeof(detect_result_group_t));
        memset(&stream_data.callplay_results, 0, sizeof(detect_result_group_t));
        
        streaming_manager.addStreamingData(std::move(stream_data));
    }
}

void inferenceScheduler(rknn_lite *person_model,
                        rknn_lite *helmet_model,
                        rknn_lite *callplay_model)
{
#ifndef TARGET_RV1126B
    dpool::ThreadPool person_queue(1);
    dpool::ThreadPool helmet_queue(1);
    dpool::ThreadPool callplay_queue(1);
#endif
    std::array<uint64_t, kMaxMonitoredStreams> last_sequences{};
    int next_stream = 0;
    cv::Mat resized(person_model->inputHeight(), person_model->inputWidth(), CV_8UC3);
    cv::Mat rgb(person_model->inputHeight(), person_model->inputWidth(), CV_8UC3);

    while (!app_stop.load(std::memory_order_relaxed)) {
        bool found_frame = false;
        for (int attempt = 0; attempt < manager.num_stream; ++attempt) {
            const int i = (next_stream + attempt) % manager.num_stream;
            auto *loader = manager.stream_loaders[i];
            cv::Mat frame;
            uint64_t sequence = 0;
            int frame_width = 0;
            int frame_height = 0;
            {
                std::lock_guard<std::mutex> lock(loader->buffer.mtx);
                sequence = loader->buffer.frame_sequence;
                if (sequence == last_sequences[i] || loader->buffer.img.empty())
                    continue;
            }
            if (!getLatestBgrFrame(loader, frame, frame_width, frame_height, &sequence))
                continue;
            last_sequences[i] = sequence;
            next_stream = (i + 1) % manager.num_stream;
            found_frame = true;

            const auto inference_start = std::chrono::steady_clock::now();
            const auto resize_start = std::chrono::steady_clock::now();
            cv::resize(frame, resized,
                       resized.size(), 0.0, 0.0, cv::INTER_LINEAR);
            g_stage_metrics.resize.record(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - resize_start).count()));
            cv::cvtColor(resized, rgb, cv::COLOR_BGR2RGB);

            detect_result_group_t person_results{};
            detect_result_group_t helmet_results{};
            detect_result_group_t tired_results{};
            detect_result_group_t callplay_results{};
            try {
#ifdef TARGET_RV1126B
                // One RV1126B NPU: serialize contexts to avoid runtime contention.
                const int person_status = person_model->interf(
                    rgb, frame_width, frame_height, person_results);
                const int helmet_status = helmet_model->interf(
                    rgb, frame_width, frame_height, helmet_results);
                const int callplay_status = callplay_model->interf(
                    rgb, frame_width, frame_height, callplay_results);
#else
                auto person_future = person_queue.submit([&]() {
                    return person_model->interf(rgb, frame_width, frame_height, person_results);
                });
                auto helmet_future = helmet_queue.submit([&]() {
                    return helmet_model->interf(rgb, frame_width, frame_height, helmet_results);
                });
                auto callplay_future = callplay_queue.submit([&]() {
                    return callplay_model->interf(rgb, frame_width, frame_height, callplay_results);
                });
                const int person_status = person_future.get();
                const int helmet_status = helmet_future.get();
                const int callplay_status = callplay_future.get();
#endif
                if (person_status < 0 || helmet_status < 0 || callplay_status < 0) {
                    std::cerr << "RKNN inference failed for stream " << i << std::endl;
                    continue;
                }
            } catch (const std::exception &e) {
                std::cerr << "Inference error in stream " << i << ": " << e.what() << std::endl;
                app_stop.store(true, std::memory_order_relaxed);
                break;
            }

            auto fused = fusion_manager.fuseDetections(
                person_results, helmet_results, tired_results, callplay_results);
            {
                std::lock_guard<std::mutex> lock(detection_states[i].mutex);
                detection_states[i].detections = std::move(fused);
                detection_states[i].source_width = frame_width;
                detection_states[i].source_height = frame_height;
            }
            const auto inference_us = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - inference_start).count();
            inference_metrics[i].record(static_cast<uint64_t>(inference_us));
            const int delay_ms = safety_state.inference_delay_ms.load(std::memory_order_relaxed);
            if (delay_ms > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
            break;
        }
        if (!found_frame)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

int main(int argc, char *argv[])
{
    // 多路场景由应用线程负责并发，避免 OpenCV 再嵌套创建工作线程。
    int opencv_threads = 2;
    if (const char *value = std::getenv("OPENCV_THREADS")) {
        try {
            opencv_threads = std::max(1, std::stoi(value));
        } catch (const std::exception &) {
            std::cerr << "Ignoring invalid OPENCV_THREADS=" << value << std::endl;
        }
    }
    cv::setNumThreads(opencv_threads);
    std::cout << "OpenCV threads=" << cv::getNumThreads() << std::endl;

    if (argc < 2)
    {
        std::cerr << "Usage: " << argv[0]
                  << " <stream_count> [rtmp_url|off] [model_dir]\n";
        return -1;
    }

    try
    {
        manager.num_stream = std::stoi(argv[1]);
    }
    catch (const std::exception &)
    {
        std::cerr << "stream_count must be an integer\n";
        return -1;
    }
    manager.num_stream = std::clamp(manager.num_stream, 1, 6);
    manager.num_stream = std::min<int>(manager.num_stream, static_cast<int>(manager.urls.size()));
    for (int i = 0; i < manager.num_stream; ++i) {
        const std::string key = "STREAM_URL_" + std::to_string(i);
        if (const char *value = std::getenv(key.c_str()); value && *value) {
            configured_stream_urls[i] = value;
            manager.urls[i] = configured_stream_urls[i].c_str();
        }
    }
    const char *model_dir_env = std::getenv("RV1126B_MODEL_DIR");
    const std::string model_dir = argc >= 4 ? argv[3]
        : (model_dir_env && *model_dir_env ? model_dir_env : "../../models");
    const std::string model_person = model_dir + "/person_relu.rknn";
    const std::string model_helmet = model_dir + "/helmet_relu.rknn";
    const std::string model_callplay = model_dir + "/callplay_relu.rknn";
    if (!validateModelTarget(model_person) || !validateModelTarget(model_helmet) ||
        !validateModelTarget(model_callplay))
        return -1;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    
    // 初始化推流配置
    StreamingConfig stream_config;
    stream_config.enable_rtmp = false;
    if (const char *value = std::getenv("RTMP_URL");
        value && *value && std::strcmp(value, "off") != 0) {
        stream_config.rtmp_url = value;
        stream_config.enable_rtmp = true;
    }
    stream_config.width = 1280;
    stream_config.height = manager.num_stream > 4 ? 1080 : 720;
    stream_config.fps = 24;
    stream_config.bitrate = 2000000;
    // 检测框已在缩放后的子画面中绘制，推流线程只读帧数据。
    stream_config.draw_detections = false;
    if (argc >= 3)
    {
        std::string output_arg(argv[2]);
        if (output_arg == "off")
            stream_config.enable_rtmp = false;
        else {
            stream_config.rtmp_url = output_arg;
            stream_config.enable_rtmp = true;
        }
    }
    
    // 初始化推流管理器
    if (!streaming_manager.initialize(stream_config)) {
        std::cerr << "Failed to initialize streaming manager" << std::endl;
        return -1;
    }
    
    // 启动推流
    streaming_manager.startStreaming();
    
    // 先加载所有解码流。
    int loaded_streams = 0;
    for (int i = 0; i < manager.num_stream; ++i)
    {
        if (!manager.load_stream(i))
        {
            app_stop.store(true);
            break;
        }
        ++loaded_streams;
    }
    manager.num_stream = loaded_streams;
    if (manager.num_stream == 0)
    {
        streaming_manager.stopStreaming();
        return -1;
    }

    // 三个模型上下文在所有视频流之间共享；RV1126B 由运行时在单 NPU 上调度。
    rknn_lite *person_model = nullptr;
    rknn_lite *helmet_model = nullptr;
    rknn_lite *callplay_model = nullptr;
    try {
        person_model = new rknn_lite(model_person.c_str(), 0, 1, 0);
        helmet_model = new rknn_lite(model_helmet.c_str(), 1, 1, 1);
        callplay_model = new rknn_lite(model_callplay.c_str(), 2, 1, 3);
    } catch (const std::exception &e) {
        std::cerr << "Failed to initialize RKNN models: " << e.what() << std::endl;
        delete callplay_model;
        delete helmet_model;
        delete person_model;
        streaming_manager.stopStreaming();
        for (int i = 0; i < manager.num_stream; ++i)
            manager.unload_stream(i);
        return -1;
    }
    rk_pool = {person_model, helmet_model, callplay_model};
    if (person_model->inputWidth() != helmet_model->inputWidth() ||
        person_model->inputHeight() != helmet_model->inputHeight() ||
        person_model->inputWidth() != callplay_model->inputWidth() ||
        person_model->inputHeight() != callplay_model->inputHeight()) {
        std::cerr << "All models must use the same input dimensions for shared preprocessing" << std::endl;
        app_stop.store(true);
    }

    std::thread inference_thread(
        inferenceScheduler, person_model, helmet_model, callplay_model);
    RuntimeMonitor runtime_monitor(manager, streaming_manager, inference_metrics,
                                   g_stage_metrics, manager.num_stream,
                                   safety_state, app_stop);
    runtime_monitor.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::thread readerThread(combineImage, std::ref(manager));
    readerThread.join();

    app_stop.store(true);
    runtime_monitor.stop();
    for (auto *loader : manager.stream_loaders)
    {
        if (loader)
        {
            loader->stopFlag.store(true);
            loader->buffer.cv.notify_all();
        }
    }

    // 停止推流
    streaming_manager.stopStreaming();

    if (inference_thread.joinable())
        inference_thread.join();

    for (int i = 0; i < manager.num_stream; ++i)
        manager.unload_stream(i);

    for (auto *model : rk_pool)
        delete model;

    return 0;
}
