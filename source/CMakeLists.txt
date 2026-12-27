cmake_minimum_required(VERSION 3.16)
project(project1_rv1126b LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "arm")
    message(FATAL_ERROR "Use the ARM32 toolchain: bash build.sh")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
find_package(Threads REQUIRED)

# 默认使用构建包内的 ARM32 依赖，可通过 -D 指定其他同架构目录。
get_filename_component(KIT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(RV1126B_DEPS_ROOT "${KIT_ROOT}/deps/armhf/usr" CACHE PATH "ARM32 dependency prefix")
set(RV1126B_SDK_ROOT "${KIT_ROOT}/sdk-mini" CACHE PATH "RV1126B SDK root")
set(RKNN_ROOT "${RV1126B_SDK_ROOT}/external/rknpu2/runtime/Linux/librknn_api")
set(DEPS_INCLUDE "${RV1126B_DEPS_ROOT}/include")
set(DEPS_LIB "${RV1126B_DEPS_ROOT}/lib")

# 交叉链接只用目标库。板端实际加载的动态库由 package_runtime.sh 打包。
set(TARGET_LIBRARIES
    "${DEPS_LIB}/libz.so"
    "${DEPS_LIB}/libavcodec.so"
    "${DEPS_LIB}/libavformat.so"
    "${DEPS_LIB}/libavutil.so"
    "${DEPS_LIB}/libopencv_core.so"
    "${DEPS_LIB}/libopencv_imgproc.so"
    "${DEPS_LIB}/librockchip_mpp.so"
    "${RKNN_ROOT}/armhf/librknnrt.so"
)

set(REQUIRED_HEADERS
    "${RKNN_ROOT}/include/rknn_api.h"
    "${DEPS_INCLUDE}/rockchip/rk_mpi.h"
    "${DEPS_INCLUDE}/libavcodec/avcodec.h"
    "${DEPS_INCLUDE}/libavformat/avformat.h"
    "${DEPS_INCLUDE}/libavutil/avutil.h"
    "${DEPS_INCLUDE}/opencv2/core.hpp"
    "${DEPS_INCLUDE}/opencv2/imgproc.hpp"
    "${DEPS_INCLUDE}/zlib.h"
)
foreach(path IN LISTS REQUIRED_HEADERS TARGET_LIBRARIES)
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "Missing ARM32 dependency: ${path}")
    endif()
endforeach()

add_executable(myDemo
    main.cpp
    lib/stream_loader.cpp
    lib/mpp_decoder.cpp
    lib/mpp_encoder.cpp
    lib/postprocess.cpp
    lib/detection_fusion_manager.cpp
    lib/streaming_manager.cpp
    lib/runtime_monitor.cpp
)

target_compile_definitions(myDemo PRIVATE TARGET_RV1126B=1)
target_include_directories(myDemo PRIVATE
    "${RKNN_ROOT}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${DEPS_INCLUDE}/rockchip"
)

# 保持工具链标准头文件优先，公共依赖目录只追加一次。
target_compile_options(myDemo PRIVATE -Wall -Wextra -idirafter "${DEPS_INCLUDE}")
target_link_libraries(myDemo PRIVATE Threads::Threads ${TARGET_LIBRARIES})

# 打包脚本直接复制构建产物，运行时从 bin/ 的同级 lib/ 加载动态库。
set_target_properties(myDemo PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED YES
    BUILD_WITH_INSTALL_RPATH YES
    INSTALL_RPATH "$ORIGIN/../lib"
)
install(TARGETS myDemo RUNTIME DESTINATION bin)
