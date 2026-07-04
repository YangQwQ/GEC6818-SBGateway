// video_player.h - 视频播放器模块 (FFmpeg + ALSA)
#ifndef VIDEO_PLAYER_H
#define VIDEO_PLAYER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*********************************** 类型定义 ***********************************/

// 视频播放器状态
typedef enum {
    VIDEO_STATE_STOPPED,   // 已停止/未打开
    VIDEO_STATE_PLAYING,   // 播放中
    VIDEO_STATE_PAUSED,    // 已暂停
} video_playback_state_t;

// 视频信息结构
typedef struct {
    char   filepath[512];    // 文件路径
    int    video_width;      // 视频宽度（像素）
    int    video_height;     // 视频高度（像素）
    float  duration_sec;     // 总时长（秒）
    double video_fps;        // 视频帧率
    int    audio_channels;   // 音频声道数
    int    audio_sample_rate; // 音频采样率
} video_info_t;

// 视频帧数据（供 LVGL 显示）
typedef struct {
    uint8_t *data;           // BGR24 像素数据 (width * height * 3)
    int      width;          // 帧宽度
    int      height;         // 帧高度
    uint32_t data_size;      // 数据大小（字节）
} video_frame_t;

// 视频文件列表项
typedef struct {
    char filename[256];      // 文件名（不含路径）
    char filepath[512];      // 完整路径
} video_file_entry_t;

/*********************************** 初始化/清理 ***********************************/

/**
 * 初始化视频播放器模块
 * 初始化 FFmpeg 全局状态，打开 ALSA 音频设备
 * @return true 成功，false 失败
 */
bool video_player_init(void);

/**
 * 清理视频播放器模块
 * 停止播放，关闭文件，释放资源
 */
void video_player_deinit(void);

/*********************************** 文件浏览 ***********************************/

/**
 * 列出指定目录中的视频文件
 * @param dir       目录路径（如 "./video"）
 * @param entries   输出：文件条目数组
 * @param max_count 数组最大容量
 * @return 实际找到的文件数量（0 表示无文件或出错）
 */
int  video_list_files(const char *dir, video_file_entry_t *entries, int max_count);

/*********************************** 播放控制 ***********************************/

/**
 * 打开视频文件并读取流信息
 * 文件打开后处于暂停状态，需调用 video_play() 开始播放
 * @param filepath 视频文件路径
 * @return true 成功，false 失败
 */
bool video_open(const char *filepath);

/**
 * 关闭当前视频文件并释放解码资源
 */
void video_close(void);

/**
 * 开始/恢复播放
 * @return true 成功，false 失败（无打开文件或已在播放）
 */
bool video_play(void);

/**
 * 暂停播放
 * @return true 成功，false 失败
 */
bool video_pause(void);

/**
 * 停止播放并重置到开头
 * @return true 成功，false 失败
 */
bool video_stop(void);

/**
 * 跳转到指定位置
 * @param position_sec 目标位置（秒）
 * @return true 成功，false 失败
 */
bool video_seek(float position_sec);

/**
 * 相对跳转（快进/倒放）
 * @param delta_sec 偏移量（秒），正数快进，负数倒放
 * @return true 成功，false 失败
 */
bool video_seek_relative(float delta_sec);

/*********************************** 音量控制 ***********************************/

/**
 * 设置音量
 * @param volume 音量值 (0-100)
 * @return true 成功，false 失败
 */
bool video_set_volume(int volume);

/**
 * 获取当前音量
 * @return 音量值 (0-100)
 */
int  video_get_volume(void);

/*********************************** 播放速度 ***********************************/

/**
 * 设置播放速度
 * @param speed 速度倍率：1.0=正常, 2.0=2倍速, 0.5=半速, -1.0=倒放
 *              非 1.0 速度时静音（仅视频）
 * @return true 成功，false 失败
 */
bool video_set_speed(float speed);

/**
 * 获取当前播放速度
 * @return 速度倍率
 */
float video_get_speed(void);

/*********************************** 状态查询 ***********************************/

/**
 * 获取当前播放状态
 * @return 播放状态枚举
 */
video_playback_state_t video_get_state(void);

/**
 * 获取视频总时长
 * @return 时长（秒），无打开文件返回 0
 */
float video_get_duration(void);

/**
 * 获取当前播放位置
 * @return 当前位置（秒），无打开文件返回 0
 */
float video_get_position(void);

/**
 * 获取视频信息
 * @param info 输出：视频信息结构
 * @return true 成功，false 失败（无打开文件）
 */
bool video_get_info(video_info_t *info);

/*********************************** 帧获取 ***********************************/

/**
 * 获取最新解码的视频帧（RGB24 格式）
 * 由 UI 线程调用，用于设置到 lv_image 组件
 * 注意：返回指针指向内部缓冲区，下次调用会覆盖
 * @return 视频帧指针，无帧可获取时返回 NULL
 */
video_frame_t* video_get_current_frame(void);

/**
 * 释放当前帧缓冲区
 * UI 线程在帧数据使用完毕后调用
 */
void video_release_frame(void);

#endif // VIDEO_PLAYER_H
