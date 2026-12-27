set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

# 编译器与 sysroot 必须来自同一套 ARM hard-float 工具链。
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES RV1126B_ARMHF_TOOLCHAIN)
get_filename_component(KIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(RV1126B_ARMHF_TOOLCHAIN
    "${KIT_ROOT}/toolchain/gcc-arm-10.3-2021.07-x86_64-arm-none-linux-gnueabihf"
    CACHE PATH "Bundled RV1126B armhf GCC toolchain")

set(CMAKE_SYSROOT
    "${RV1126B_ARMHF_TOOLCHAIN}/arm-none-linux-gnueabihf/libc")
set(CMAKE_C_COMPILER
    "${RV1126B_ARMHF_TOOLCHAIN}/bin/arm-none-linux-gnueabihf-gcc")
set(CMAKE_CXX_COMPILER
    "${RV1126B_ARMHF_TOOLCHAIN}/bin/arm-none-linux-gnueabihf-g++")

foreach(path IN ITEMS "${CMAKE_C_COMPILER}" "${CMAKE_CXX_COMPILER}" "${CMAKE_SYSROOT}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "Missing ARM32 toolchain component: ${path}")
    endif()
endforeach()

# 构建工具在主机查找，库和头文件只在目标环境查找。
set(CMAKE_FIND_ROOT_PATH "${CMAKE_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_C_FLAGS_INIT "-march=armv7-a -mfpu=neon")
set(CMAKE_CXX_FLAGS_INIT "-march=armv7-a -mfpu=neon")
