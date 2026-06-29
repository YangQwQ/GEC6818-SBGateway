// video_player.c - 视频播放器实现 (FFmpeg 解码 + ALSA 音频)
//
// 架构：
//   video_open() → 启动后台解码线程
//   解码线程循环：av_read_frame() → 视频包解码 → 帧缓冲 → 音频包解码 → ALSA 写入
//   控制命令(play/pause/seek/stop/volume)通过 mutex + cond 传递
//   UI 线程通过 video_get_current_frame() 获取最新帧

#include "video_player.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#include <alsa/asoundlib.h>
#include <dirent.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/*********************************** 内部常量 ***********************************/

#define MAX_FRAME_WIDTH   1024
#define MAX_FRAME_HEIGHT  600
#define FRAME_BUFFER_SIZE (MAX_FRAME_WIDTH * MAX_FRAME_HEIGHT * 3)  // RGB24
#define SEEK_THRESHOLD_SEC 3.0  // seek 阈值（秒），小于此值用逐帧读取代替 av_seek_frame

// 音频
#define ALSA_DEVICE       "plughw:0,0"
#define AUDIO_BUFFER_SIZE (192000 * 4)  // 足够大的音频缓冲

/*********************************** 内部状态 ***********************************/

// 视频播放器内部状态
typedef struct {
    // --- FFmpeg ---
    AVFormatContext *fmt_ctx;
    AVCodecContext  *video_ctx;
    AVCodecContext  *audio_ctx;
    AVStream        *video_stream;
    AVStream        *audio_stream;
    int              video_stream_idx;
    int              audio_stream_idx;
    struct SwsContext   *sws_ctx;       // 图像缩放上下文
    struct SwrContext   *swr_ctx;       // 音频重采样上下文
    AVRational          video_time_base; // 视频流时间基

    // --- ALSA ---
    snd_pcm_t      *pcm_handle;
    int             audio_sample_rate;
    int             audio_channels;

    // --- 状态 ---
    video_playback_state_t state;
    bool            seeking;           // 正在 seek
    float           seek_target_sec;   // seek 目标位置（秒）
    int             volume;            // 0-100
    float           speed;             // 播放速度倍率
    float           duration_sec;      // 视频总时长
    float           current_pos_sec;   // 当前播放位置

    // --- 帧缓冲（UI 读取）---
    uint8_t        *frame_buffer;      // RGB24 帧数据
    int             frame_width;
    int             frame_height;
    uint32_t        frame_size;
    pthread_mutex_t frame_mutex;       // 保护帧缓冲
    bool            frame_ready;       // 是否有新帧

    // --- 线程控制 ---
    pthread_t        decode_thread;
    pthread_mutex_t  mutex;            // 主互斥锁
    pthread_cond_t   cmd_cond;         // 命令条件变量
    bool             thread_running;
    bool             quit;             // 退出信号

    // --- 视频信息 ---
    video_info_t     info;

    // --- 帧计数（用于限帧）---
    double           last_frame_pts;
    int64_t          start_time_us;    // 播放开始时间（实时）
    double           start_pts;        // 播放开始时的 PTS
} video_ctx_t;

static video_ctx_t g_video = {0};
static bool g_initialized = false;

// 支持的视频文件扩展名
static const char *VIDEO_EXTENSIONS[] = {
    ".mp4", ".avi", ".mkv", ".mov", ".m4v",
    ".mpg", ".mpeg", ".ts", NULL
};

/*********************************** 内部辅助函数 ***********************************/

// FFmpeg 中断回调 — 让 av_read_frame 等阻塞调用在 quit 时立即返回
static int ffmpeg_interrupt_cb(void *ctx) {
  (void)ctx;
  return g_video.quit ? 1 : 0;
}

static bool has_video_extension(const char *filename) {
    const char *ext = strrchr(filename, '.');
    if (!ext) return false;
    for (int i = 0; VIDEO_EXTENSIONS[i]; i++) {
        if (strcasecmp(ext, VIDEO_EXTENSIONS[i]) == 0) return true;
    }
    return false;
}

// ALSA: 将音量百分比转换为线性系数 (0..1.0)
static inline float volume_to_gain(int volume) {
    if (volume <= 0)  return 0.0f;
    if (volume >= 100) return 1.0f;
    return volume / 100.0f;
}

/*********************************** ALSA 音频 ***********************************/

static bool alsa_open(snd_pcm_t **handle, int sample_rate, int channels) {
    int err;

    err = snd_pcm_open(handle, ALSA_DEVICE, SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        printf("[VideoPlayer] ALSA open failed: %s\n", snd_strerror(err));
        return false;
    }

    err = snd_pcm_set_params(*handle,
                             SND_PCM_FORMAT_S16_LE,
                             SND_PCM_ACCESS_RW_INTERLEAVED,
                             channels,
                             sample_rate,
                             1,    // 允许重采样
                             500000); // 500ms 延迟
    if (err < 0) {
        printf("[VideoPlayer] ALSA set_params failed: %s\n", snd_strerror(err));
        snd_pcm_close(*handle);
        *handle = NULL;
        return false;
    }

    return true;
}

static void alsa_close(snd_pcm_t *handle) {
    if (handle) {
        snd_pcm_drain(handle);
        snd_pcm_close(handle);
    }
}

// 对 S16 音频样本应用音量（原地）
static void apply_volume(int16_t *samples, int frame_count, int channels, float gain) {
    if (gain >= 0.999f) return;  // 无衰减，跳过
    int total = frame_count * channels;
    for (int i = 0; i < total; i++) {
        int32_t s = (int32_t)(samples[i] * gain);
        if (s > 32767)  s = 32767;
        if (s < -32768) s = -32768;
        samples[i] = (int16_t)s;
    }
}

/*********************************** FFmpeg 解码线程 ***********************************/

// 打开解码器
static bool open_codec(AVFormatContext *fmt_ctx, int stream_idx,
                       AVCodecContext **codec_ctx, AVStream **stream) {
    AVCodecParameters *params = fmt_ctx->streams[stream_idx]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(params->codec_id);
    if (!codec) {
        const char *codec_name = avcodec_get_name(params->codec_id);
        printf("[VideoPlayer] Decoder not found for stream %d (%s)\n",
               stream_idx, codec_name ? codec_name : "unknown");
        return false;
    }

    *codec_ctx = avcodec_alloc_context3(codec);
    if (!*codec_ctx) {
        printf("[VideoPlayer] Failed to allocate codec context\n");
        return false;
    }

    if (avcodec_parameters_to_context(*codec_ctx, params) < 0) {
        printf("[VideoPlayer] Failed to copy codec params\n");
        avcodec_free_context(codec_ctx);
        return false;
    }

    // 低延迟优化
    (*codec_ctx)->thread_count = 2;       // 双线程解码
    (*codec_ctx)->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;

    if (avcodec_open2(*codec_ctx, codec, NULL) < 0) {
        printf("[VideoPlayer] Failed to open codec\n");
        avcodec_free_context(codec_ctx);
        return false;
    }

    *stream = fmt_ctx->streams[stream_idx];
    return true;
}

// 初始化图像缩放器
static bool init_scaler(AVCodecContext *ctx, int src_w, int src_h,
                        enum AVPixelFormat src_fmt, struct SwsContext **sws_ctx) {
    // 目标：缩放到适合屏幕（保持宽高比，最大 1024x600）
    int dst_w = src_w;
    int dst_h = src_h;

    if (dst_w > MAX_FRAME_WIDTH || dst_h > MAX_FRAME_HEIGHT) {
        float scale_w = (float)MAX_FRAME_WIDTH  / dst_w;
        float scale_h = (float)MAX_FRAME_HEIGHT / dst_h;
        float scale   = (scale_w < scale_h) ? scale_w : scale_h;
        dst_w = (int)(dst_w * scale) & ~1;  // 对齐到偶数
        dst_h = (int)(dst_h * scale) & ~1;
    }

    printf("[VideoPlayer] Scaler: %dx%d → %dx%d\n", src_w, src_h, dst_w, dst_h);

    // 分配帧缓冲（RGB24, 对齐到 4 字节，ARM 安全）
    int stride  = ((dst_w * 3) + 3) & ~3;
    int buf_size = stride * dst_h;
    if (g_video.frame_buffer) {
        free(g_video.frame_buffer);
    }
    g_video.frame_buffer = (uint8_t *)malloc(buf_size + 64);
    if (!g_video.frame_buffer) {
        printf("[VideoPlayer] Failed to allocate frame buffer\n");
        return false;
    }
    g_video.frame_width  = dst_w;
    g_video.frame_height = dst_h;
    g_video.frame_size   = buf_size;

    // 创建缩放上下文（RGB24 — ARM 软件回退稳定，BGRA 的回退路径有对齐问题）
    *sws_ctx = sws_getContext(src_w, src_h, src_fmt,
                              dst_w, dst_h, AV_PIX_FMT_BGR24,
                              SWS_BILINEAR, NULL, NULL, NULL);
    if (!*sws_ctx) {
        printf("[VideoPlayer] Failed to create sws context\n");
        return false;
    }

    return true;
}

// 初始化解码相关资源
static bool init_decoder(const char *filepath) {
    // 打开文件
    if (avformat_open_input(&g_video.fmt_ctx, filepath, NULL, NULL) < 0) {
        printf("[VideoPlayer] Failed to open: %s\n", filepath);
        return false;
    }

    // 设置中断回调，让 av_read_frame 在 quit 时立即返回
    g_video.fmt_ctx->interrupt_callback.callback = ffmpeg_interrupt_cb;
    g_video.fmt_ctx->interrupt_callback.opaque = NULL;

    if (avformat_find_stream_info(g_video.fmt_ctx, NULL) < 0) {
        printf("[VideoPlayer] Failed to find stream info\n");
        return false;
    }

    // 查找视频流和音频流
    g_video.video_stream_idx = -1;
    g_video.audio_stream_idx = -1;

    for (unsigned i = 0; i < g_video.fmt_ctx->nb_streams; i++) {
        enum AVMediaType type = g_video.fmt_ctx->streams[i]->codecpar->codec_type;
        if (type == AVMEDIA_TYPE_VIDEO && g_video.video_stream_idx < 0) {
            g_video.video_stream_idx = i;
        } else if (type == AVMEDIA_TYPE_AUDIO && g_video.audio_stream_idx < 0) {
            g_video.audio_stream_idx = i;
        }
    }

    if (g_video.video_stream_idx < 0) {
        printf("[VideoPlayer] No video stream found\n");
        return false;
    }

    int vi = g_video.video_stream_idx;
    int ai = g_video.audio_stream_idx;

    // 打开视频解码器
    if (!open_codec(g_video.fmt_ctx, vi, &g_video.video_ctx, &g_video.video_stream)) {
        return false;
    }
    g_video.video_time_base = g_video.video_stream->time_base;

    // 初始化图像缩放器
    AVCodecParameters *vpar = g_video.fmt_ctx->streams[vi]->codecpar;
    if (!init_scaler(g_video.video_ctx, vpar->width, vpar->height,
                     vpar->format, &g_video.sws_ctx)) {
        return false;
    }

    // 打开音频解码器（如果有）
    if (ai >= 0) {
        if (!open_codec(g_video.fmt_ctx, ai, &g_video.audio_ctx, &g_video.audio_stream)) {
            printf("[VideoPlayer] Audio codec open failed, video only\n");
            g_video.audio_stream_idx = -1;
        } else {
            // 打开 ALSA
            AVCodecParameters *apar = g_video.fmt_ctx->streams[ai]->codecpar;
            g_video.audio_sample_rate = apar->sample_rate;
            g_video.audio_channels    = apar->ch_layout.nb_channels;
            if (g_video.audio_channels < 1) g_video.audio_channels = 1;

            printf("[VideoPlayer] Audio: %d Hz, %d channel(s)\n",
                   g_video.audio_sample_rate, g_video.audio_channels);

            if (!alsa_open(&g_video.pcm_handle, g_video.audio_sample_rate,
                           g_video.audio_channels)) {
                printf("[VideoPlayer] ALSA open failed, video only\n");
                avcodec_free_context(&g_video.audio_ctx);
                g_video.audio_stream_idx = -1;
            } else {
                // 初始化音频重采样器
                AVChannelLayout out_ch_layout;
                memset(&out_ch_layout, 0, sizeof(out_ch_layout));
                if (g_video.audio_channels == 1) {
                    out_ch_layout.order       = AV_CHANNEL_ORDER_NATIVE;
                    out_ch_layout.nb_channels = 1;
                    out_ch_layout.u.mask      = AV_CH_LAYOUT_MONO;
                } else {
                    out_ch_layout.order       = AV_CHANNEL_ORDER_NATIVE;
                    out_ch_layout.nb_channels = 2;
                    out_ch_layout.u.mask      = AV_CH_LAYOUT_STEREO;
                }

                int ret = swr_alloc_set_opts2(&g_video.swr_ctx,
                    &out_ch_layout, AV_SAMPLE_FMT_S16, g_video.audio_sample_rate,
                    &apar->ch_layout, (enum AVSampleFormat)apar->format, apar->sample_rate,
                    0, NULL);
                if (ret < 0 || swr_init(g_video.swr_ctx) < 0) {
                    printf("[VideoPlayer] Swr init failed, video only\n");
                    swr_free(&g_video.swr_ctx);
                    alsa_close(g_video.pcm_handle);
                    g_video.pcm_handle = NULL;
                    avcodec_free_context(&g_video.audio_ctx);
                    g_video.audio_stream_idx = -1;
                }
            }
        }
    } else {
        printf("[VideoPlayer] No audio stream\n");
    }

    // 填充视频信息
    g_video.duration_sec = (float)g_video.fmt_ctx->duration / AV_TIME_BASE;
    if (g_video.duration_sec < 0) {
        // 尝试从视频流获取时长
        if (g_video.video_stream->duration > 0) {
            g_video.duration_sec = (float)(g_video.video_stream->duration *
                av_q2d(g_video.video_time_base));
        } else {
            g_video.duration_sec = 0;
        }
    }

    strncpy(g_video.info.filepath, filepath, sizeof(g_video.info.filepath) - 1);
    g_video.info.video_width       = g_video.video_ctx->width;
    g_video.info.video_height      = g_video.video_ctx->height;
    g_video.info.duration_sec      = g_video.duration_sec;
    g_video.info.video_fps         = av_q2d(g_video.video_stream->avg_frame_rate);
    g_video.info.audio_channels    = g_video.audio_channels;
    g_video.info.audio_sample_rate = g_video.audio_sample_rate;

    printf("[VideoPlayer] Duration: %.1fs, FPS: %.2f, Size: %dx%d\n",
           g_video.duration_sec, g_video.info.video_fps,
           g_video.video_ctx->width, g_video.video_ctx->height);

    return true;
}

// 释放解码资源
static void release_decoder(void) {
    if (g_video.sws_ctx) {
        sws_freeContext(g_video.sws_ctx);
        g_video.sws_ctx = NULL;
    }
    if (g_video.swr_ctx) {
        swr_free(&g_video.swr_ctx);
        g_video.swr_ctx = NULL;
    }
    if (g_video.video_ctx) {
        avcodec_free_context(&g_video.video_ctx);
        g_video.video_ctx = NULL;
    }
    if (g_video.audio_ctx) {
        avcodec_free_context(&g_video.audio_ctx);
        g_video.audio_ctx = NULL;
    }
    if (g_video.fmt_ctx) {
        avformat_close_input(&g_video.fmt_ctx);
        g_video.fmt_ctx = NULL;
    }
    if (g_video.pcm_handle) {
        alsa_close(g_video.pcm_handle);
        g_video.pcm_handle = NULL;
    }
    if (g_video.frame_buffer) {
        free(g_video.frame_buffer);
        g_video.frame_buffer = NULL;
    }
    g_video.frame_ready = false;
}

// 将帧写入帧缓冲（线程安全）
static void update_frame_buffer(AVFrame *frame) {
    pthread_mutex_lock(&g_video.frame_mutex);

    uint8_t *dest[1] = { g_video.frame_buffer };
    int      stride = ((g_video.frame_width * 3) + 3) & ~3;
    int      linesize[1] = { stride };

    sws_scale(g_video.sws_ctx,
              (const uint8_t *const *)frame->data,
              frame->linesize,
              0,
              g_video.video_ctx->height,
              dest,
              linesize);

    g_video.frame_ready = true;
    pthread_mutex_unlock(&g_video.frame_mutex);
}

// 处理音频帧
static void process_audio_frame(AVFrame *frame) {
    if (!g_video.pcm_handle || !g_video.swr_ctx) return;

    // 重采样到 S16
    int dst_samples = swr_get_out_samples(g_video.swr_ctx, frame->nb_samples);
    if (dst_samples <= 0) dst_samples = frame->nb_samples;

    int buf_size = dst_samples * g_video.audio_channels * sizeof(int16_t) + 256;
    uint8_t *buf = (uint8_t *)malloc(buf_size);
    if (!buf) return;

    int out_samples = swr_convert(g_video.swr_ctx, &buf, dst_samples,
                                  (const uint8_t **)frame->data, frame->nb_samples);
    if (out_samples > 0) {
        // 应用音量
        float gain = volume_to_gain(g_video.volume);
        apply_volume((int16_t *)buf, out_samples, g_video.audio_channels, gain);

        // 写入 ALSA
        int written = snd_pcm_writei(g_video.pcm_handle, buf, out_samples);
        if (written < 0) {
            // ALSA underrun，尝试恢复
            snd_pcm_recover(g_video.pcm_handle, written, 0);
        }
    }
    free(buf);
}

// 根据 PTS 控制视频帧显示节奏
static void sync_frame_timing(double frame_pts) {
    float local_speed;
    pthread_mutex_lock(&g_video.mutex);
    local_speed = g_video.speed;
    pthread_mutex_unlock(&g_video.mutex);

    if (local_speed < 0) return;  // 倒放在外部处理

    // 仅正常速度 + 有音频时用 ALSA 同步；其他速度一律走视频 PTS 时序
    bool use_audio_sync = (g_video.pcm_handle != NULL && local_speed == 1.0f);

    if (use_audio_sync) {
        static int64_t last_frame_time = 0;
        int64_t now = av_gettime_relative();
        if (last_frame_time > 0) {
            int64_t elapsed = now - last_frame_time;
            int64_t min_interval = 16000; // ~60fps max
            if (elapsed < min_interval) {
                av_usleep((unsigned)(min_interval - elapsed));
            }
        }
        last_frame_time = av_gettime_relative();
    } else {
        // 非正常速度 / 无音频：基于 PTS 差值 + 速度控制帧间隔
        if (g_video.last_frame_pts > 0 && frame_pts > g_video.last_frame_pts) {
            double frame_duration = frame_pts - g_video.last_frame_pts;
            if (frame_duration > 0 && frame_duration < 1.0) {
                double wait = frame_duration / (double)local_speed;
                if (wait > 0 && wait < 2.0) {
                    av_usleep((unsigned)(wait * 1000000));
                }
            }
        }
    }
    g_video.last_frame_pts = frame_pts;
}

// 执行 seek 操作
static void do_seek(float target_sec) {
    int vi = g_video.video_stream_idx;
    int ai = g_video.audio_stream_idx;

    int64_t seek_target = (int64_t)(target_sec * AV_TIME_BASE);

    int ret = av_seek_frame(g_video.fmt_ctx, -1, seek_target,
                            AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        // 回退：尝试只 seek 视频流
        int64_t ts = av_rescale_q(seek_target, AV_TIME_BASE_Q,
                                  g_video.video_time_base);
        av_seek_frame(g_video.fmt_ctx, vi, ts, AVSEEK_FLAG_BACKWARD);
    }

    // 清空解码器缓冲区
    avcodec_flush_buffers(g_video.video_ctx);
    if (ai >= 0 && g_video.audio_ctx) {
        avcodec_flush_buffers(g_video.audio_ctx);
        if (g_video.pcm_handle) { snd_pcm_drop(g_video.pcm_handle); snd_pcm_prepare(g_video.pcm_handle); }
        if (g_video.swr_ctx) swr_convert(g_video.swr_ctx, NULL, 0, NULL, 0);
    }

    g_video.last_frame_pts = -1;
    g_video.current_pos_sec = target_sec;

    printf("[VideoPlayer] Seeked to %.1fs\n", target_sec);
}

// 主解码线程
static void *decode_thread_func(void *arg) {
    (void)arg;
    AVPacket *pkt = av_packet_alloc();
    AVFrame  *frame = av_frame_alloc();
    if (!pkt || !frame) {
        printf("[VideoPlayer] Failed to alloc frame/packet\n");
        av_packet_free(&pkt);
        av_frame_free(&frame);
        return NULL;
    }

    printf("[VideoPlayer] Decode thread started\n");

    while (!g_video.quit) {
        // === 等待播放命令 ===
        pthread_mutex_lock(&g_video.mutex);
        while (g_video.state != VIDEO_STATE_PLAYING && !g_video.quit) {
            pthread_cond_wait(&g_video.cmd_cond, &g_video.mutex);
        }
        pthread_mutex_unlock(&g_video.mutex);

        if (g_video.quit) break;

        // === 主解码循环 ===
        while (!g_video.quit) {
            // 检查是否暂停/停止
            pthread_mutex_lock(&g_video.mutex);
            if (g_video.state != VIDEO_STATE_PLAYING) {
                pthread_mutex_unlock(&g_video.mutex);
                break;  // 回到等待循环
            }

            // 检查 seek 请求
            if (g_video.seeking) {
                float target = g_video.seek_target_sec;
                g_video.seeking = false;
                pthread_mutex_unlock(&g_video.mutex);
                do_seek(target);
                pthread_mutex_lock(&g_video.mutex);
            }
            pthread_mutex_unlock(&g_video.mutex);

            // === 处理倒放模式 ===
            pthread_mutex_lock(&g_video.mutex);
            float cur_speed = g_video.speed;
            float cur_pos   = g_video.current_pos_sec;
            pthread_mutex_unlock(&g_video.mutex);

            if (cur_speed < 0) {
                // 倒放：step-back seek → 解码到目标帧 → 显示 → 回退位置
                // 倒放时暂停音频
                if (g_video.pcm_handle) snd_pcm_drop(g_video.pcm_handle);

                int vi = g_video.video_stream_idx;
                double fps = av_q2d(g_video.video_stream->avg_frame_rate);
                if (fps <= 0) fps = 25.0;
                double frame_interval = 1.0 / fps;
                float step = (float)frame_interval;

                float target_sec = cur_pos - step;
                if (target_sec < 0) { target_sec = 0; }

                // Seek 到目标前 1 秒，确保有足够的前导帧
                float seek_from = target_sec - 1.0f;
                if (seek_from < 0) seek_from = 0;

                int64_t seek_ts = av_rescale_q((int64_t)(seek_from * AV_TIME_BASE),
                                               AV_TIME_BASE_Q,
                                               g_video.video_stream->time_base);
                av_seek_frame(g_video.fmt_ctx, vi, seek_ts, AVSEEK_FLAG_BACKWARD);
                avcodec_flush_buffers(g_video.video_ctx);

                // 解码找到 ≤ target_sec 中 PTS 最大的帧
                double best_pts = -1.0;
                AVFrame *best = NULL;
                AVFrame *rev_frame = av_frame_alloc();
                AVPacket *rev_pkt = av_packet_alloc();
                int max_packets = 300;  // 安全上限，防止无限循环

                while (max_packets-- > 0 && rev_frame && rev_pkt &&
                       av_read_frame(g_video.fmt_ctx, rev_pkt) >= 0) {
                    if (rev_pkt->stream_index == vi) {
                        avcodec_send_packet(g_video.video_ctx, rev_pkt);
                        while (avcodec_receive_frame(g_video.video_ctx, rev_frame) == 0) {
                            double pts = (rev_frame->pts != AV_NOPTS_VALUE)
                                ? (double)rev_frame->pts * av_q2d(g_video.video_time_base)
                                : (double)rev_frame->pkt_dts * av_q2d(g_video.video_time_base);

                            if (pts <= target_sec && pts > best_pts) {
                                best_pts = pts;
                                if (!best) best = av_frame_clone(rev_frame);
                                else av_frame_copy(best, rev_frame);
                            }
                            // 超过 target 一定余量后停止搜索
                            if (pts > target_sec + step * 2) {
                                av_packet_unref(rev_pkt);
                                max_packets = 0;  // 跳出外层 while
                                goto reverse_done;
                            }
                        }
                    }
                    av_packet_unref(rev_pkt);
                }
                reverse_done:

                // 回退没找到帧则至少推进 cur_pos（防止死循环）
                if (best && best_pts >= 0) {
                    update_frame_buffer(best);
                    pthread_mutex_lock(&g_video.mutex);
                    g_video.current_pos_sec = (float)best_pts;
                    pthread_mutex_unlock(&g_video.mutex);
                } else {
                    // fallback：直接改位置避免卡死
                    pthread_mutex_lock(&g_video.mutex);
                    g_video.current_pos_sec = target_sec;
                    pthread_mutex_unlock(&g_video.mutex);
                }

                av_frame_free(&best);
                av_frame_free(&rev_frame);
                av_packet_free(&rev_pkt);

                // 到开头则暂停
                pthread_mutex_lock(&g_video.mutex);
                float updated_pos = g_video.current_pos_sec;
                pthread_mutex_unlock(&g_video.mutex);
                if (updated_pos <= step) {
                    pthread_mutex_lock(&g_video.mutex);
                    g_video.state = VIDEO_STATE_PAUSED;
                    pthread_mutex_unlock(&g_video.mutex);
                    break;
                }

                av_usleep((unsigned)(frame_interval * 1000000));
                continue;
            }

            // === 正常前向播放 ===
            // 读取一个包
            int ret = av_read_frame(g_video.fmt_ctx, pkt);
            if (ret < 0) {
                if (ret == AVERROR_EOF || ret == AVERROR_EXIT) {
                    printf("[VideoPlayer] End of file\n");
                    // 结束播放
                    pthread_mutex_lock(&g_video.mutex);
                    g_video.state = VIDEO_STATE_STOPPED;
                    g_video.current_pos_sec = 0;
                    pthread_mutex_unlock(&g_video.mutex);
                    break;
                }
                // 其他错误，继续
                av_usleep(1000);
                continue;
            }

            // 视频包
            if (pkt->stream_index == g_video.video_stream_idx) {
                ret = avcodec_send_packet(g_video.video_ctx, pkt);
                if (ret == 0) {
                    while (avcodec_receive_frame(g_video.video_ctx, frame) == 0) {
                        // 计算 PTS（秒）
                        double pts = 0;
                        if (frame->pts != AV_NOPTS_VALUE) {
                            pts = (double)frame->pts * av_q2d(g_video.video_time_base);
                        } else if (frame->pkt_dts != AV_NOPTS_VALUE) {
                            pts = (double)frame->pkt_dts * av_q2d(g_video.video_time_base);
                        }

                        // 同步帧时序
                        sync_frame_timing(pts);

                        // 更新帧缓冲
                        update_frame_buffer(frame);

                        // 更新位置
                        pthread_mutex_lock(&g_video.mutex);
                        g_video.current_pos_sec = (float)pts;
                        pthread_mutex_unlock(&g_video.mutex);
                    }
                }
            }

            // 音频包（仅在正常速度时播放，其他速度静音）
            if (pkt->stream_index == g_video.audio_stream_idx) {
                pthread_mutex_lock(&g_video.mutex);
                float audio_speed = g_video.speed;
                pthread_mutex_unlock(&g_video.mutex);

                if (audio_speed == 1.0f) {
                    ret = avcodec_send_packet(g_video.audio_ctx, pkt);
                    if (ret == 0) {
                        while (avcodec_receive_frame(g_video.audio_ctx, frame) == 0) {
                            process_audio_frame(frame);
                        }
                    }
                }
                // 非 1x 速度：丢弃音频包
            }

            av_packet_unref(pkt);
        }
    }

    av_packet_free(&pkt);
    av_frame_free(&frame);
    printf("[VideoPlayer] Decode thread stopped\n");
    return NULL;
}

/*********************************** 公开 API 实现 ***********************************/

bool video_player_init(void) {
    if (g_initialized) return true;

    memset(&g_video, 0, sizeof(g_video));

    g_video.state   = VIDEO_STATE_STOPPED;
    g_video.volume  = 80;  // 默认音量 80%
    g_video.speed   = 1.0f; // 默认正常速度
    g_video.video_stream_idx = -1;
    g_video.audio_stream_idx = -1;

    pthread_mutex_init(&g_video.mutex, NULL);
    pthread_mutex_init(&g_video.frame_mutex, NULL);
    pthread_cond_init(&g_video.cmd_cond, NULL);

    g_initialized = true;
    printf("[VideoPlayer] Initialized\n");
    return true;
}

void video_player_deinit(void) {
    if (!g_initialized) return;

    // 停止播放
    video_close();

    // 等待线程退出
    if (g_video.thread_running) {
        g_video.quit = true;
        pthread_cond_broadcast(&g_video.cmd_cond);
        pthread_join(g_video.decode_thread, NULL);
        g_video.thread_running = false;
    }

    pthread_mutex_destroy(&g_video.mutex);
    pthread_mutex_destroy(&g_video.frame_mutex);
    pthread_cond_destroy(&g_video.cmd_cond);

    memset(&g_video, 0, sizeof(g_video));
    g_initialized = false;
    printf("[VideoPlayer] Deinitialized\n");
}

int video_list_files(const char *dir, video_file_entry_t *entries, int max_count) {
    if (!dir || !entries || max_count <= 0) return 0;

    DIR *d = opendir(dir);
    if (!d) {
        printf("[VideoPlayer] Cannot open directory: %s\n", dir);
        return 0;
    }

    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL && count < max_count) {
        // 先检查扩展名（快速过滤），再用 stat 确认是普通文件
        if (!has_video_extension(entry->d_name)) continue;

        char fullpath[1024];
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, entry->d_name);
        struct stat st;
        if (stat(fullpath, &st) != 0) continue;
        if (!S_ISREG(st.st_mode)) continue;

        strncpy(entries[count].filename, entry->d_name,
                sizeof(entries[count].filename) - 1);
        strncpy(entries[count].filepath, fullpath,
                sizeof(entries[count].filepath) - 1);
        count++;
    }

    closedir(d);
    return count;
}

bool video_open(const char *filepath) {
    if (!g_initialized || !filepath) return false;

    // 先关闭之前的文件
    video_close();

    pthread_mutex_lock(&g_video.mutex);

    if (!init_decoder(filepath)) {
        pthread_mutex_unlock(&g_video.mutex);
        return false;
    }

    g_video.state = VIDEO_STATE_PAUSED;  // 打开后暂停，等待 play 命令
    g_video.current_pos_sec = 0;
    g_video.last_frame_pts = -1;
    g_video.speed = 1.0f;               // 重置为正常速度（切换视频时清理旧速度）
    g_video.seeking = false;            // 清理残留的 seek 请求

    // 启动解码线程
    g_video.quit = false;
    g_video.thread_running = true;
    if (pthread_create(&g_video.decode_thread, NULL, decode_thread_func, NULL) != 0) {
        printf("[VideoPlayer] Failed to create decode thread\n");
        g_video.thread_running = false;
        release_decoder();
        pthread_mutex_unlock(&g_video.mutex);
        return false;
    }

    printf("[VideoPlayer] Opened: %s\n", filepath);
    pthread_mutex_unlock(&g_video.mutex);
    return true;
}

void video_close(void) {
    if (!g_initialized) return;

    pthread_mutex_lock(&g_video.mutex);

    g_video.state = VIDEO_STATE_STOPPED;
    g_video.quit = true;
    pthread_cond_broadcast(&g_video.cmd_cond);

    pthread_mutex_unlock(&g_video.mutex);

    // 等待线程退出
    if (g_video.thread_running) {
        pthread_join(g_video.decode_thread, NULL);
        g_video.thread_running = false;
    }

    pthread_mutex_lock(&g_video.mutex);
    release_decoder();
    g_video.quit = false;
    g_video.video_stream_idx = -1;
    g_video.audio_stream_idx = -1;
    pthread_mutex_unlock(&g_video.mutex);

    printf("[VideoPlayer] Closed\n");
}

bool video_play(void) {
    if (!g_initialized) return false;

    pthread_mutex_lock(&g_video.mutex);

    if (g_video.state == VIDEO_STATE_PLAYING) {
        pthread_mutex_unlock(&g_video.mutex);
        return true;  // 已经在播放
    }

    if (g_video.fmt_ctx == NULL) {
        pthread_mutex_unlock(&g_video.mutex);
        printf("[VideoPlayer] No file opened\n");
        return false;
    }

    // 如果已停止（播放完毕），从头开始
    if (g_video.state == VIDEO_STATE_STOPPED && g_video.current_pos_sec <= 0) {
        g_video.seeking   = true;
        g_video.seek_target_sec = 0;
    }

    g_video.state = VIDEO_STATE_PLAYING;

    // 如果有音频且 ALSA 已打开，准备 ALSA
    if (g_video.pcm_handle) {
        snd_pcm_prepare(g_video.pcm_handle);
    }

    pthread_cond_signal(&g_video.cmd_cond);
    pthread_mutex_unlock(&g_video.mutex);

    printf("[VideoPlayer] Playing\n");
    return true;
}

bool video_pause(void) {
    if (!g_initialized) return false;

    pthread_mutex_lock(&g_video.mutex);

    if (g_video.state != VIDEO_STATE_PLAYING) {
        pthread_mutex_unlock(&g_video.mutex);
        return false;
    }

    g_video.state = VIDEO_STATE_PAUSED;

    // 暂停 ALSA
    if (g_video.pcm_handle) {
        snd_pcm_drop(g_video.pcm_handle);
    }

    pthread_mutex_unlock(&g_video.mutex);

    printf("[VideoPlayer] Paused\n");
    return true;
}

bool video_stop(void) {
    if (!g_initialized) return false;

    pthread_mutex_lock(&g_video.mutex);

    if (g_video.fmt_ctx == NULL) {
        pthread_mutex_unlock(&g_video.mutex);
        return false;
    }

    g_video.state = VIDEO_STATE_STOPPED;
    g_video.seeking = true;
    g_video.seek_target_sec = 0;

    // 暂停 ALSA
    if (g_video.pcm_handle) {
        snd_pcm_drop(g_video.pcm_handle);
    }

    pthread_mutex_unlock(&g_video.mutex);

    printf("[VideoPlayer] Stopped\n");
    return true;
}

bool video_seek(float position_sec) {
    if (!g_initialized) return false;

    pthread_mutex_lock(&g_video.mutex);

    if (g_video.fmt_ctx == NULL) {
        pthread_mutex_unlock(&g_video.mutex);
        return false;
    }

    if (position_sec < 0) position_sec = 0;
    if (position_sec > g_video.duration_sec) position_sec = g_video.duration_sec;

    g_video.seeking        = true;
    g_video.seek_target_sec = position_sec;

    pthread_mutex_unlock(&g_video.mutex);

    printf("[VideoPlayer] Seek to %.1fs\n", position_sec);
    return true;
}

bool video_seek_relative(float delta_sec) {
    if (!g_initialized) return false;

    pthread_mutex_lock(&g_video.mutex);
    float current = g_video.current_pos_sec;
    pthread_mutex_unlock(&g_video.mutex);

    return video_seek(current + delta_sec);
}

bool video_set_volume(int volume) {
    if (!g_initialized) return false;

    pthread_mutex_lock(&g_video.mutex);
    if (volume < 0)   volume = 0;
    if (volume > 100) volume = 100;
    g_video.volume = volume;
    pthread_mutex_unlock(&g_video.mutex);

    return true;
}

int video_get_volume(void) {
    if (!g_initialized) return 0;

    pthread_mutex_lock(&g_video.mutex);
    int vol = g_video.volume;
    pthread_mutex_unlock(&g_video.mutex);

    return vol;
}

video_playback_state_t video_get_state(void) {
    if (!g_initialized) return VIDEO_STATE_STOPPED;

    pthread_mutex_lock(&g_video.mutex);
    video_playback_state_t s = g_video.state;
    pthread_mutex_unlock(&g_video.mutex);

    return s;
}

float video_get_duration(void) {
    if (!g_initialized) return 0;
    return g_video.duration_sec;
}

float video_get_position(void) {
    if (!g_initialized) return 0;

    pthread_mutex_lock(&g_video.mutex);
    float pos = g_video.current_pos_sec;
    pthread_mutex_unlock(&g_video.mutex);

    return pos;
}

bool video_get_info(video_info_t *info) {
    if (!g_initialized || !info) return false;

    pthread_mutex_lock(&g_video.mutex);
    if (g_video.fmt_ctx == NULL) {
        pthread_mutex_unlock(&g_video.mutex);
        return false;
    }
    *info = g_video.info;
    pthread_mutex_unlock(&g_video.mutex);

    return true;
}

video_frame_t* video_get_current_frame(void) {
    if (!g_initialized) return NULL;

    static video_frame_t frame_out;

    pthread_mutex_lock(&g_video.frame_mutex);

    if (!g_video.frame_ready || !g_video.frame_buffer) {
        pthread_mutex_unlock(&g_video.frame_mutex);
        return NULL;
    }

    frame_out.data      = g_video.frame_buffer;
    frame_out.width     = g_video.frame_width;
    frame_out.height    = g_video.frame_height;
    frame_out.data_size = g_video.frame_size;

    pthread_mutex_unlock(&g_video.frame_mutex);

    return &frame_out;
}

void video_release_frame(void) {
    // 帧缓冲是持久的，不需要释放
    // 此函数预留用于未来使用双缓冲时标记帧已被消费
    pthread_mutex_lock(&g_video.frame_mutex);
    g_video.frame_ready = false;
    pthread_mutex_unlock(&g_video.frame_mutex);
}

bool video_set_speed(float speed) {
    if (!g_initialized) return false;
    if (speed == 0) speed = 0.1f;  // 不允许完全静止

    pthread_mutex_lock(&g_video.mutex);
    g_video.speed = speed;

    // 非正常速度时暂停 ALSA（静音）
    if (speed != 1.0f && g_video.pcm_handle) {
        snd_pcm_drop(g_video.pcm_handle);
    } else if (speed == 1.0f && g_video.pcm_handle && g_video.state == VIDEO_STATE_PLAYING) {
        snd_pcm_prepare(g_video.pcm_handle);
    }

    pthread_mutex_unlock(&g_video.mutex);

    printf("[VideoPlayer] Speed: %.1fx\n", speed);
    return true;
}

float video_get_speed(void) {
    if (!g_initialized) return 1.0f;

    pthread_mutex_lock(&g_video.mutex);
    float s = g_video.speed;
    pthread_mutex_unlock(&g_video.mutex);

    return s;
}
