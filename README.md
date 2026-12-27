# RV1126B 多路视频检测（ARM32）

项目在 RV1126B 上通过 MPP 硬件解码视频，使用 RKNN 模型检测人员、安全帽和手机相关行为，可将多路画面拼接后通过 RTMP 推送。

**首次运行默认循环播放 4 路本地视频，关闭推流。** 已有 `output/project1-rv1126b-arm32.tar` 时可直接部署。修改过源码时，先[重新编译](#从源码编译)。

## 部署到开发板

目标环境为 ARMv7/armhf，已验证的固件使用 Linux 6.1.157 和 `/lib/ld-linux-armhf.so.3`。以下主机命令均在项目根目录执行，请将示例 IP 换成开发板地址。

### 自动部署

主机需要 Bash、SSH 和 SCP。板端需有可写的 `/userdata` 目录，以及 `tar`、`mktemp` 和 `sha256sum`。

```bash
bash deploy_to_board.sh root@192.168.137.134 /userdata
```

脚本上传并校验新包，随后启动 `config/test.conf`。升级时会保留板端 `config/*.conf`，停止旧进程，并将旧目录改名为 `project1-rv1126b-arm32.previous.时间戳`。请为 TAR 包和新旧目录预留空间。

**升级后仍默认启动测试配置。** 如需恢复推流，按下文切换配置。若要回退，停止新程序，将新目录移到其他位置，再把备份目录恢复为原名并启动。

### 手动部署（仅首次安装）

将 `output/project1-rv1126b-arm32.tar` 上传到开发板的 `/userdata`，在板端依次执行。校验失败时请停止安装并重新上传。

```sh
cd /userdata
tar -xf project1-rv1126b-arm32.tar
cd project1-rv1126b-arm32
sha256sum -c SHA256SUMS && ./start.sh
```

## 检查运行状态

在开发板上查看日志。启动脚本只检查进程是否存活，需结合日志确认各路都在解码和推理。

```sh
cd /userdata/project1-rv1126b-arm32
tail -f myDemo.log
```

默认配置下，观察多个监控周期，确认 `[monitor] stream=0` 至 `stream=3` 的 `decode` 和 `infer` 持续有输出。关闭推流时 `output encode=0` 属于正常现象。按 Ctrl+C 退出日志查看，后台程序继续运行。

## 配置摄像头和推流

在板端运行目录编辑 `config/app.conf`。随包的这份配置仍读取本地视频，仅开启了 RTMP 输出。接入摄像头时还需修改每路输入地址。

| 配置项 | 用途 |
| --- | --- |
| `STREAM_COUNT` | 视频路数，支持 1～6 路 |
| `STREAM_URL_0` 至 `STREAM_URL_5` | 从 0 开始按路配置本地文件或网络流 |
| `RTMP_URL` | 设为 `off` 关闭推流，或填写可用的 RTMP 服务器地址 |
| `OPENCV_THREADS` | OpenCV 线程数，默认 2 |

例如，接入两路 RTSP 摄像头并推送拼接画面时，将下列示例地址换成实际地址。流媒体服务器需单独准备。

```sh
STREAM_COUNT=2
STREAM_URL_0='rtsp://192.168.1.101:554/stream1'
STREAM_URL_1='rtsp://192.168.1.102:554/stream1'
RTMP_URL='rtmp://192.168.1.100/live/result'
OPENCV_THREADS=2
```

切换配置前先停止当前进程。前台调试可将第二条命令换为 `./run.sh ./config/app.conf`。

```sh
./stop.sh
./start.sh ./config/app.conf
```

## 从源码编译

使用 x86_64 Linux 主机，安装 Bash、CMake 3.16 或更高版本、Make、file、GNU tar 和 sha256sum。项目已包含 ARM32 交叉工具链、精简 SDK 和目标平台依赖。

```bash
bash build.sh
```

`output/build/` 为本地构建目录，不纳入 Git。需要替换配套依赖时，可在 CMake 配置阶段指定 `RV1126B_DEPS_ROOT` 和 `RV1126B_SDK_ROOT`，两者均需提供 ARM32 版本。

编译生成 `output/build/myDemo`，随后自动打包到 `output/project1-rv1126b-arm32.tar`。如果只修改了 `assets/` 中的配置、模型、媒体或 `runtime/` 下的脚本，可复用已有程序，执行 `bash package_runtime.sh`。重新打包会替换输出目录，请在源目录修改文件。

### 常见问题

- **CMake 提示路径不匹配**
  换机或移动工程后，先将 `output/build` 改名备份，再运行 `bash build.sh`。
- **编译器提示 Permission denied**
  从 Windows 复制项目后，检查 `toolchain/` 下编译器及其辅助程序的执行权限。
- **MPP 报错或视频打开失败**
  `deps/armhf/usr/lib` 用于交叉链接，`runtime-libs/` 用于板端运行。保留与板端驱动配套的 `librockchip_mpp.so.1`，避免用工具链中的同名库替换。

开发时可从 [程序入口](source/main.cpp) 和 [业务代码审查与修改建议](doc/业务代码审查与修改建议.md) 开始阅读。
