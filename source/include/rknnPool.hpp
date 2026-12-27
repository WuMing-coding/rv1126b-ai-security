#ifndef _rknnPool_H
#define _rknnPool_H

#include <queue>
#include <vector>
#include <iostream>
#include <algorithm>
#include <climits>
#include <cstring>
#include <mutex>
#include <string>
#include <stdexcept>
#include <rknn_api.h>
#include "postprocess.h"
#include "opencv2/core/core.hpp"
#include "opencv2/imgcodecs.hpp"
#include "opencv2/imgproc.hpp"
#include "ThreadPool.hpp"
using cv::Mat;
using std::queue;
using std::vector;

static unsigned char *load_data(FILE *fp, size_t ofst, size_t sz);
static unsigned char *load_model(const char *filename, int *model_size);

class rknn_lite
{
private:
    rknn_context rkModel = 0;
    unsigned char *model_data = nullptr;
    rknn_sdk_version version;
    rknn_input_output_num io_num;
    rknn_tensor_attr *input_attrs = nullptr;
    rknn_tensor_attr *output_attrs = nullptr;
    rknn_tensor_attr input_mem_attr{};
    rknn_tensor_mem *input_mem = nullptr;
    std::vector<rknn_tensor_attr> output_mem_attrs;
    std::vector<rknn_tensor_mem *> output_mems;
    std::mutex inference_mutex;
    int ret;
    int channel = 3;
    int width = 0;
    int height = 0;
    int class_num = 0;
    int id;

    void releaseResources() noexcept;
    [[noreturn]] void fail(const std::string &message);

public:
    int interf(const Mat &rgb_image, int original_width, int original_height,
               detect_result_group_t &detect_result_group);
    int inputWidth() const { return width; }
    int inputHeight() const { return height; }
    rknn_lite(const char *dst, int n, int class_num, int id);
    ~rknn_lite();
    rknn_lite(const rknn_lite &) = delete;
    rknn_lite &operator=(const rknn_lite &) = delete;
};

void rknn_lite::releaseResources() noexcept
{
    if (rkModel) {
        for (auto *mem : output_mems) {
            if (mem)
                rknn_destroy_mem(rkModel, mem);
        }
        if (input_mem)
            rknn_destroy_mem(rkModel, input_mem);
        rknn_destroy(rkModel);
    }
    output_mems.clear();
    input_mem = nullptr;
    rkModel = 0;
    delete[] input_attrs;
    delete[] output_attrs;
    input_attrs = nullptr;
    output_attrs = nullptr;
    if (model_data)
        free(model_data);
    model_data = nullptr;
}

[[noreturn]] void rknn_lite::fail(const std::string &message)
{
    releaseResources();
    throw std::runtime_error(message);
}

rknn_lite::rknn_lite(const char *model_name, int n, int class_num, int id)
{
    this->class_num = class_num;
    this->id = id;
    /* Create the neural network */
    std::cout << "Loading model id = " << id << " from " << model_name << std::endl;
    int model_data_size = 0;
    // 读取模型文件数据
    model_data = load_model(model_name, &model_data_size);
    if (!model_data || model_data_size <= 0)
        fail(std::string("Failed to load RKNN model: ") + model_name);
    // 通过模型文件初始化rknn类
    ret = rknn_init(&rkModel, model_data, model_data_size, 0, NULL);
    if (ret < 0)
        fail("rknn_init failed ret=" + std::to_string(ret));
#ifndef TARGET_RV1126B
    rknn_core_mask core_mask;
    if (n == 0)
        core_mask = RKNN_NPU_CORE_0;
    else if (n == 1)
        core_mask = RKNN_NPU_CORE_1;
    else
        core_mask = RKNN_NPU_CORE_2;
    ret = rknn_set_core_mask(rkModel, core_mask);
    if (ret < 0)
        fail("rknn_set_core_mask failed ret=" + std::to_string(ret));
#else
    (void)n;
    // RV1126B exposes one NPU. AUTO is the only useful scheduling policy;
    // RK3588 core masks are invalid on this target.
#endif

    // 初始化rknn类的版本
    ret = rknn_query(rkModel, RKNN_QUERY_SDK_VERSION, &version, sizeof(rknn_sdk_version));
    if (ret < 0)
        fail("Failed to query RKNN SDK version ret=" + std::to_string(ret));

    // 获取模型的输入参数
    ret = rknn_query(rkModel, RKNN_QUERY_IN_OUT_NUM, &io_num, sizeof(io_num));
    if (ret < 0)
        fail("Failed to query RKNN I/O counts ret=" + std::to_string(ret));
    if (io_num.n_input != 1 || io_num.n_output != 3)
        fail("YOLOv5 model must have exactly 1 input and 3 outputs");

    // 设置输入数组
    input_attrs = new rknn_tensor_attr[io_num.n_input];
    memset(input_attrs, 0, sizeof(*input_attrs) * io_num.n_input);
    for (uint32_t i = 0; i < io_num.n_input; i++)
    {
        input_attrs[i].index = i;
        ret = rknn_query(rkModel, RKNN_QUERY_INPUT_ATTR, &(input_attrs[i]), sizeof(rknn_tensor_attr));
        if (ret < 0)
            fail("Failed to query RKNN input attributes ret=" + std::to_string(ret));
    }

    // 设置输出数组
    output_attrs = new rknn_tensor_attr[io_num.n_output];
    memset(output_attrs, 0, sizeof(*output_attrs) * io_num.n_output);
    for (uint32_t i = 0; i < io_num.n_output; i++)
    {
        output_attrs[i].index = i;
        ret = rknn_query(rkModel, RKNN_QUERY_OUTPUT_ATTR, &(output_attrs[i]), sizeof(rknn_tensor_attr));
        if (ret < 0)
            fail("Failed to query RKNN output attributes ret=" + std::to_string(ret));
    }

    // 设置输入参数
    if (input_attrs[0].fmt == RKNN_TENSOR_NCHW)
    {
        channel = input_attrs[0].dims[1];
        height = input_attrs[0].dims[2];
        width = input_attrs[0].dims[3];
    }
    else
    {
        height = input_attrs[0].dims[1];
        width = input_attrs[0].dims[2];
        channel = input_attrs[0].dims[3];
    }

    std::cout << "Model id=" << id << " input fmt=" << input_attrs[0].fmt
              << " dims=";
    for (uint32_t i = 0; i < input_attrs[0].n_dims; ++i)
        std::cout << input_attrs[0].dims[i] << (i + 1 == input_attrs[0].n_dims ? "" : "x");
    std::cout << " parsed=" << width << "x" << height << "x" << channel << std::endl;
    if (width <= 0 || height <= 0 || channel <= 0)
        fail("Invalid RKNN input dimensions");
    if (channel != 3 || width % 32 != 0 || height % 32 != 0)
        fail("YOLOv5 model input must be 3-channel and divisible by 32");

    const uint32_t output_channels = static_cast<uint32_t>(3 * (class_num + 5));
    for (uint32_t i = 0; i < io_num.n_output; ++i) {
        const uint32_t stride = 8U << i;
        const uint32_t expected_elements = output_channels *
            static_cast<uint32_t>(height / stride) *
            static_cast<uint32_t>(width / stride);
        if (output_attrs[i].type != RKNN_TENSOR_INT8 ||
            output_attrs[i].n_elems != expected_elements) {
            fail("RKNN output layout/class count does not match YOLOv5 postprocess");
        }
    }

    std::cout << "RKNN runtime=" << version.api_version
              << " driver=" << version.drv_version << std::endl;

    // 使用持久化 RKNN tensor memory。输入保持 UINT8/NHWC，由运行时完成模型量化转换。
    memset(&input_mem_attr, 0, sizeof(input_mem_attr));
    input_mem_attr.index = 0;
    ret = rknn_query(rkModel, RKNN_QUERY_NATIVE_INPUT_ATTR,
                     &input_mem_attr, sizeof(input_mem_attr));
    if (ret < 0)
        fail("Failed to query native RKNN input attributes ret=" + std::to_string(ret));
    input_mem_attr.type = RKNN_TENSOR_UINT8;
    input_mem_attr.fmt = RKNN_TENSOR_NHWC;
    input_mem_attr.pass_through = 0;
    const uint32_t input_bytes = static_cast<uint32_t>(width * height * channel);
    const uint32_t input_allocation = std::max(input_mem_attr.size_with_stride, input_bytes);
    input_mem = rknn_create_mem(rkModel, input_allocation);
    if (!input_mem)
        fail("Failed to allocate RKNN input tensor memory");
    memset(input_mem->virt_addr, 0, input_mem->size);
    ret = rknn_set_io_mem(rkModel, input_mem, &input_mem_attr);
    if (ret < 0)
        fail("Failed to bind RKNN input tensor memory ret=" + std::to_string(ret));

    output_mem_attrs.assign(output_attrs, output_attrs + io_num.n_output);
    output_mems.resize(io_num.n_output, nullptr);
    for (uint32_t i = 0; i < io_num.n_output; ++i) {
        output_mem_attrs[i].type = RKNN_TENSOR_INT8;
        const uint32_t output_bytes = std::max(output_mem_attrs[i].size_with_stride,
                                               output_mem_attrs[i].size);
        output_mems[i] = rknn_create_mem(rkModel, output_bytes);
        if (!output_mems[i])
            fail("Failed to allocate RKNN output tensor memory");
        ret = rknn_set_io_mem(rkModel, output_mems[i], &output_mem_attrs[i]);
        if (ret < 0)
            fail("Failed to bind RKNN output tensor memory ret=" + std::to_string(ret));
    }
    std::cout << "Model id=" << id << " persistent RKNN I/O enabled, input="
              << input_mem->size << " bytes" << std::endl;
}

rknn_lite::~rknn_lite()
{
    releaseResources();
}

int rknn_lite::interf(const Mat &rgb_image, int original_width, int original_height,
                      detect_result_group_t &detect_result_group)
{
    std::lock_guard<std::mutex> inference_lock(inference_mutex);
    detect_result_group.count = 0;
    if (io_num.n_input != 1 || io_num.n_output < 3 || rgb_image.empty() ||
        rgb_image.cols != width || rgb_image.rows != height ||
        original_width <= 0 || original_height <= 0 || !input_mem)
        return -1;

    const size_t source_stride = rgb_image.step;
    const size_t row_bytes = static_cast<size_t>(width) * channel;
    const size_t destination_stride = input_mem_attr.w_stride > 0
        ? static_cast<size_t>(input_mem_attr.w_stride) * channel
        : row_bytes;
    if (destination_stride * height > input_mem->size)
        return -1;
    auto *destination = static_cast<uint8_t *>(input_mem->virt_addr);
    for (int row = 0; row < height; ++row) {
        memcpy(destination + row * destination_stride,
               rgb_image.data + row * source_stride, row_bytes);
    }

    ret = rknn_run(rkModel, NULL);
    if (ret < 0)
        return ret;

    const float nms_threshold = NMS_THRESH;
    const float box_conf_threshold = BOX_THRESH;

    float scale_w = (float)width / original_width;
    float scale_h = (float)height / original_height;

    std::vector<float> out_scales;
    std::vector<int32_t> out_zps;
    for (uint32_t i = 0; i < io_num.n_output; ++i)
    {
        out_scales.push_back(output_attrs[i].scale);
        out_zps.push_back(output_attrs[i].zp);
    }

    post_process((int8_t *)output_mems[0]->virt_addr,
                 (int8_t *)output_mems[1]->virt_addr,
                 (int8_t *)output_mems[2]->virt_addr, height, width,
                 box_conf_threshold, nms_threshold, scale_w, scale_h, out_zps, out_scales, &detect_result_group, class_num);
    return 0;
}

static unsigned char *load_data(FILE *fp, size_t ofst, size_t sz)
{
    unsigned char *data;
    int ret;

    data = NULL;

    if (NULL == fp)
    {
        return NULL;
    }

    ret = fseek(fp, ofst, SEEK_SET);
    if (ret != 0)
    {
        printf("blob seek failure.\n");
        return NULL;
    }

    data = (unsigned char *)malloc(sz);
    if (data == NULL)
    {
        printf("buffer malloc failure.\n");
        return NULL;
    }
    const size_t read_bytes = fread(data, 1, sz, fp);
    if (read_bytes != sz) {
        free(data);
        return NULL;
    }
    return data;
}

static unsigned char *load_model(const char *filename, int *model_size)
{
    FILE *fp;
    unsigned char *data;

    fp = fopen(filename, "rb");
    if (NULL == fp)
    {
        printf("Open file %s failed.\n", filename);
        return NULL;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long file_size = ftell(fp);
    if (file_size <= 0 || file_size > INT_MAX) {
        fclose(fp);
        return NULL;
    }
    int size = static_cast<int>(file_size);

    data = load_data(fp, 0, size);

    fclose(fp);

    *model_size = size;
    return data;
}

#endif
