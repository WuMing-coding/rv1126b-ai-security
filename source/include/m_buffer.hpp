#include <opencv2/opencv.hpp>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

struct Mbuffer{
    cv::Mat img;
    std::mutex mtx;
    std::condition_variable cv;
    uint64_t frame_sequence = 0;
    std::atomic<uint64_t> decoded_frames{0};
    int frame_width = 0;
    int frame_height = 0;
    // 本地文件限速：每输出一帧后 sleep，避免倍速（解码可能一包多帧）
    int frame_interval_ms = 0;  // 0 = 不限速
    bool throttle = false;
    // 解码主链路保持连续 NV12，仅在推理/显示分支按需转换。
    cv::Mat nv12_work;
    // 同一帧只做一次 NV12 -> BGR 转换，推理和拼图分支共享结果。
    cv::Mat bgr_img;
    uint64_t bgr_sequence = 0;
};
