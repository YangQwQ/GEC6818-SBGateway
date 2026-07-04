# 视频播放功能 — 交叉编译与部署说明

## 依赖库总览

| 库 | 版本 | 路径 | 链接方式 |
|----|------|------|----------|
| FFmpeg | 5.1.5 | `prebuilt/ffmpeg/` | 动态链接 (.so) |
| ALSA | 1.2.12 | `prebuilt/alsa/` | 动态链接 (.so) |

**目标**: ARM 32-bit (arm-none-linux-gnueabi), soft-float, EABI5
**编译器**: GCC 5.4.0 (Buildroot 2016.11)
**编译日期**: 2026-07-04

## FFmpeg 库 (`prebuilt/ffmpeg/lib/`)

| 库文件 | 大小 | 用途 |
|--------|------|------|
| `libavcodec.so.59` | 1.6M | 音视频编解码器 |
| `libavformat.so.59` | 397K | 容器格式解复用 |
| `libavutil.so.57` | 442K | 工具函数 |
| `libswscale.so.6` | 341K | 图像缩放/色彩转换 |
| `libswresample.so.4` | 80K | 音频重采样 |
| `libavfilter.so.8` | 105K | 音视频滤镜 |

**总大小**: ~3MB（共享库），运行时动态加载，不计入二进制体积。

## 启用的功能

### 视频解码
- H.264 / AVC (.mp4, .mov, .mkv)
- H.265 / HEVC (.mp4, .mkv)
- MPEG-4 / DivX (.avi, .mp4)
- MPEG-1/2 (.mpg, .mpeg)
- MJPEG (.avi, .mjpeg)

### 音频解码
- AAC (.mp4, .m4a, .aac)
- MP3 (.mp3)
- AC3 (.ac3)
- FLAC (.flac)
- PCM 16-bit (.wav)

### 容器格式
- MP4 / MOV / M4V
- AVI
- Matroska (MKV)
- MPEG-PS / MPEG-TS

### 其他
- 图像缩放 (swscale) — 用于将解码帧转换到显示分辨率
- 音频重采样 (swresample) — 用于将解码音频转换到 ALSA 兼容格式

## 重新编译命令

如需重新编译 FFmpeg（例如添加更多解码器）：

```bash
# 1. 下载源码
cd /tmp
wget https://ffmpeg.org/releases/ffmpeg-5.1.5.tar.xz
tar xf ffmpeg-5.1.5.tar.xz
cd ffmpeg-5.1.5

# 2. 设置工具链 PATH
export PATH="/usr/local/arm/5.4.0/usr/bin:$PATH"

# 3. 配置
./configure \
  --cross-prefix=arm-linux- \
  --target-os=linux \
  --arch=armv7-a \
  --cpu=cortex-a15 \
  --enable-cross-compile \
  --prefix=/home/yang/SBGateway/prebuilt/ffmpeg \
  --enable-small \
  --disable-everything \
  --enable-decoder=h264,hevc,mpeg4,mpeg2video,mpeg1video,mjpeg,aac,mp3,ac3,flac,pcm_s16le \
  --enable-demuxer=mov,avi,matroska,mp4,m4v,mpegps,mpegts,mpegvideo,aac,mp3,wav,flac \
  --enable-parser=h264,hevc,mpeg4video,mpegaudio,aac,ac3,flac \
  --enable-protocol=file \
  --enable-filter=scale,format,transpose \
  --enable-swscale \
  --enable-swresample \
  --enable-encoder=pcm_s16le \
  --disable-programs \
  --disable-doc \
  --disable-avdevice \
  --disable-postproc \
  --disable-network \
  --enable-static \
  --enable-shared

# 4. 编译并安装
make -j$(nproc)
make install

# 5. 验证（应显示 ARM ELF32 EABI5）
file /home/yang/SBGateway/prebuilt/ffmpeg/lib/libavcodec.so.59
```

## ALSA 库 (`alsa/lib/`)

| 库文件 | 大小 | 用途 |
|--------|------|------|
| `libasound.a` | ~1.7M | ALSA 音频输出 |

### ALSA 重新编译命令

```bash
cd /tmp
wget https://www.alsa-project.org/files/pub/lib/alsa-lib-1.2.12.tar.bz2
tar xf alsa-lib-1.2.12.tar.bz2
cd alsa-lib-1.2.12

export PATH="/usr/local/arm/5.4.0/usr/bin:$PATH"
CC=arm-linux-gcc ./configure \
  --host=arm-none-linux-gnueabi \
  --prefix=/home/yang/SBGateway/prebuilt/alsa \
  --disable-static \
  --enable-shared \
  --disable-python \
  --disable-alisp \
  --disable-old-symbols

make -j$(nproc)
make install
```

## 部署到开发板

### 需要的文件

FFmpeg 和 ALSA 均采用动态链接。

```bash
# 1. 部署 FFmpeg 和 ALSA 共享库到开发板（首次或更新 .so 时需要）
# FFmpeg
scp -O prebuilt/ffmpeg/lib/*.so.* root@192.168.137.2:/lib/
# ALSA
scp -O prebuilt/alsa/lib/libasound.so.2.0.0 root@192.168.137.2:/lib/

ssh root@192.168.137.2 "
cd /lib
# FFmpeg symlinks
ln -sf libavcodec.so.59.37.100 libavcodec.so.59 && ln -sf libavcodec.so.59 libavcodec.so
ln -sf libavformat.so.59.27.100 libavformat.so.59 && ln -sf libavformat.so.59 libavformat.so
ln -sf libavutil.so.57.28.100 libavutil.so.57 && ln -sf libavutil.so.57 libavutil.so
ln -sf libswscale.so.6.7.100 libswscale.so.6 && ln -sf libswscale.so.6 libswscale.so
ln -sf libswresample.so.4.7.100 libswresample.so.4 && ln -sf libswresample.so.4 libswresample.so
# ALSA symlinks
ln -sf libasound.so.2.0.0 libasound.so.2 && ln -sf libasound.so.2 libasound.so
"

# 2. 部署主程序
make send

# 视频文件放在开发板的 video/ 目录
# 在开发板上执行：
mkdir -p /root/video
# 通过 scp 传视频文件：
# scp video.mp4 root@192.168.137.2:/root/video/
```

### 开发板 ALSA 驱动

开发板内核需要 ALSA 音频驱动。大多数 GEC6818 固件已包含。验证：

```bash
# SSH 到开发板执行
ls /dev/snd/       # 应有 pcmC0D0p 等设备节点
aplay -l           # 列出音频设备
```

如果 `/dev/snd/` 不存在，需要加载 ALSA 内核模块或确认内核已编译音频驱动。

### 视频文件建议

- **推荐分辨率**: 最高 720p (1280x720)
- **推荐编码**: H.264 (视频) + AAC (音频)
- **推荐容器**: MP4
- **文件位置**: 开发板 `./video/` 目录
- **帧率**: 建议 24-30fps

> S5P6818 的 Cortex-A53 八核软解 1080p H.264 会吃力（约 15-25fps），720p 更稳定（25-30fps）。

## video_player API 快速参考

```c
// 初始化（main.c 中已调用）
video_player_init();

// 浏览 video 文件夹
video_file_entry_t files[100];
int count = video_list_files("./video", files, 100);

// 播放视频
video_open("video/demo.mp4");  // 打开（打开后处于暂停状态）
video_play();                   // 开始播放
video_pause();                  // 暂停
video_seek(30.0f);              // 跳到 30 秒
video_seek_relative(10.0f);     // 快进 10 秒
video_seek_relative(-10.0f);    // 倒放 10 秒
video_stop();                   // 停止（回到开头）
video_close();                  // 关闭文件

// 音量
video_set_volume(80);           // 设置音量 0-100
int vol = video_get_volume();   // 获取当前音量

// 获取当前帧（供 LVGL 显示）
video_frame_t *frame = video_get_current_frame();
// frame->data   — RGB24 像素数据
// frame->width  — 帧宽度
// frame->height — 帧高度
// 将 frame->data 设置到 lv_image 组件即可显示
video_release_frame();  // 标记帧已消费

// 状态查询
float dur = video_get_duration();     // 总时长（秒）
float pos = video_get_position();     // 当前位置（秒）
bool playing = (video_get_state() == VIDEO_STATE_PLAYING);
```
