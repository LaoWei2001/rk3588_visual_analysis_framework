#include "application/control/remote_dataset.h"
/**
 * @file frame_inlet.cpp
 * @brief 视频帧入口
 *
 * pipeline_submit_frame 是 GStreamer appsink 回调调用的唯一帧入口，每解码一帧就调用一次。
 *
 * 每帧做三件事（顺序固定）：
 *   1. FPS 节流 + 交错调度（phase-offset）：按 max_fps 决定本帧是否"处理"（推理通道与传统算法通道都限频）
 *   2. 只传递稳定的 DMA-BUF 引用；Logic 调用 business_frame()/source_frame() 时才生成 BGR
 *   3. 分流：
 *      - 推理通道(存在启用且配置完整的模型)：inference_process_source → TaskQueue → infer_worker
 *      - 传统算法通道(无启用模型)：发布最新帧给独立 logic worker
 *      - 显示：不论是否推理，均将最新解码帧推入 g_display_queues（单槽覆盖）
 *
 * 每 5 秒打印一次每通道的 recv/throttle/enq/replace/drop 统计。
 */

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <pthread.h>
#include <utility>

#include "common/logging.h"
#include "common/pthread_lock.h"
#include "frame_source_owner.h"
#include "frame_transform.h"
#include "image_convert.h"
#include "media/recorder/event_video_recorder.h"
#include "media/rtsp/rtsp_streamer.h"
#include "pipeline_internal.h"
#include "pipeline_runtime.h"
#include "vision/inference/inference_engine.h"

/*======================== 送帧统计（每通道，仅 pipeline_submit_frame 访问）========================*/

struct FeedStats
{
    uint64_t recv = 0;     /* appsink 收到的总帧数 */
    uint64_t enq = 0;      /* 成功入推理队列的帧数 */
    uint64_t replace = 0;  /* 用新帧替换尚未处理的旧 pending 帧 */
    uint64_t drop = 0;     /* 未能送入推理引擎的帧数（停机、重载或帧导入失败） */
    uint64_t throttle = 0; /* FPS 节流跳过的帧数 */
    uint64_t log_last_ms = 0;
    uint64_t next_due_us = 0;         /* FPS 节流：下次允许推理的时刻（微秒） */
    uint64_t preview_token_ts_us = 0; /* 自动预览令牌桶上次补充时间 */
    double preview_tokens = 1.0;      /* 小容量令牌桶：吸收实时流到帧抖动，不积累画面 */
};

static FeedStats g_feed[MAX_CHANNEL_NUM];
static pthread_mutex_t g_feed_mtx = PTHREAD_MUTEX_INITIALIZER;
static constexpr uint64_t FEED_LOG_WINDOW_MS = 5000;

/*======================== 节流计时重置（供 pipeline_channel_offline/online 调用）========================*/

void feed_stats_reset(int chnId)
{
    if (chnId < 0 || chnId >= MAX_CHANNEL_NUM)
        return;
    pthread_mutex_lock(&g_feed_mtx);
    g_feed[chnId].next_due_us = 0; /* 下次帧到达时重新计算 phase-offset */
    g_feed[chnId].preview_token_ts_us = 0;
    g_feed[chnId].preview_tokens = 1.0;
    pthread_mutex_unlock(&g_feed_mtx);
}

/*======================== pipeline_submit_frame ========================*/

int pipeline_submit_frame(char *imgData, FrameInputDesc imgDesc)
{
    if (!app_ctrl_has_channel(imgDesc.chnId))
        return -1;

    const int ch = imgDesc.chnId;
    const int fmt_int = rga_format_from_name(imgDesc.fmt);
    const uint64_t frame_steady_us = steady_now_us();
    const uint64_t frame_steady_ms = frame_steady_us / 1000ULL;
    const uint64_t frame_unix_ms = system_now_ms();
    const auto runtime = app_ctrl_get_runtime_snapshot();
    const ChannelConfig *channel_config = app_ctrl_runtime_channel_config(runtime, ch);
    if (!channel_config)
        return -1;
    if (g_feed[ch].log_last_ms == 0)
        g_feed[ch].log_last_ms = frame_steady_ms;

    /* 原始分辨率事件录像入口。函数内部按配置FPS节流，回调线程只复制命中的源帧；
     * 颜色转换、JPEG环形缓冲和MP4编码均在录像线程执行。 */
    if (channel_config->event_video.enable)
    {
        const std::string &record_overlay = channel_config->event_video.overlay;
        const EventVideoOverlayMode overlay_mode =
            (record_overlay == "custom" || record_overlay == "all") ? EVENT_VIDEO_OVERLAY_DISPLAY
                                                                    : EVENT_VIDEO_OVERLAY_NONE;
        event_video_recorder_push_source_frame(ch, imgData, fmt_int, imgDesc.width, imgDesc.height, imgDesc.horStride,
                                               imgDesc.verStride, channel_config->event_video.fps,
                                               channel_config->event_video.pre_sec, overlay_mode);
    }

    /* ---- FPS 节流（phase-offset 交错调度）----
     * 对推理通道与传统算法通道(无启用模型)都生效：后者也要按 max_fps 限频跑 logic
     * (需要 640 BGR 帧)，而不是每解码帧都跑。是否真正进 NPU 另由 infer_enabled 单独控制。*/
    int will_process = imgDesc.single_frame ? 1 : 0;
    uint64_t throttle_period_us = 0;
    if (!will_process)
    {
        const int max_fps = std::max(1, channel_config->max_fps);
        const uint64_t period_us = static_cast<uint64_t>(1000000 / max_fps);
        throttle_period_us = period_us;
        const uint64_t now_us = frame_steady_us;

        pthread_mutex_lock(&g_feed_mtx);
        uint64_t due_us = g_feed[ch].next_due_us;
        if (due_us == 0)
        {
            const int chn_cnt = std::max(1, app_ctrl_get_chn_nums());
            const int display_order = std::max(0, app_ctrl_get_channel_display_order(ch));
            const uint64_t phase_us =
                (period_us * static_cast<uint64_t>(display_order)) / static_cast<uint64_t>(chn_cnt);
            due_us = now_us + phase_us;
            g_feed[ch].next_due_us = due_us;
        }
        if (now_us < due_us)
        {
            g_feed[ch].throttle++;
        }
        else
        {
            uint64_t next_due = due_us + period_us;
            if (now_us > due_us + period_us * 2ULL)
                next_due = now_us + period_us / 2ULL;
            g_feed[ch].next_due_us = next_due;
            will_process = 1;
        }
        pthread_mutex_unlock(&g_feed_mtx);
    }

    /* ---- 单次加锁更新通道输入状态、获取 frame_seq 及文件活跃跟踪 ---- */
    int infer_enabled = config_utils::is_channel_infer_enabled(*channel_config) ? 1 : 0;
    int64_t current_frame_seq = 0;
    std::shared_ptr<FrameActivity> file_activity;
    const bool need_file_activity = will_process && channel_config->stream.src_type == "file";
    {
        PthreadLock lock(g_pCtrl->chn_mtx[ch]);
        auto &state = g_pCtrl->channels_state[ch];
        ++state.received_frames;
        state.last_input_steady_ms = frame_steady_ms;
        state.src_w_now = imgDesc.width;
        state.src_h_now = imgDesc.height;
        if (state.capture_state != vision::VideoChannelState::Failed)
        {
            state.capture_state = vision::VideoChannelState::Streaming;
            state.capture_error[0] = '\0';
        }
        if (!state.infer_runtime_enable)
            infer_enabled = 0;
        current_frame_seq = ++state.input_frame_seq;
        if (need_file_activity)
            file_activity = std::make_shared<FrameActivity>(state.pending_analysis, state.playback_wakeup);
    }

    /* ---- 构造 ChannelRawFrame（供非推理异步路径 + dispatch 兜底）---- */
    ChannelRawFrame raw_frame;
    raw_frame.width = imgDesc.width;
    raw_frame.height = imgDesc.height;
    raw_frame.frame_steady_ms = frame_steady_ms;
    raw_frame.frame_unix_ms = frame_unix_ms;
    raw_frame.video_time_ms = imgDesc.video_time_ms;
    raw_frame.activity = std::move(file_activity);
    const bool manual_capture = remote_dataset_manual_active(ch);
    if ((!infer_enabled && will_process) || manual_capture)
    {
        auto source_owner = retain_frame_source_buffer(imgDesc.source_buffer);
        auto imported = source_owner ? rga_import_src_fd(imgDesc.fd, imgDesc.width, imgDesc.height, imgDesc.horStride,
                                                         imgDesc.verStride, fmt_int)
                                     : nullptr;
        const bool has_imported_source = static_cast<bool>(imported);
        raw_frame.lazy_frame = std::make_shared<LazyVideoFrame>(
            ch, std::move(imported), imgDesc.width, imgDesc.height, imgDesc.horStride, imgDesc.verStride, fmt_int,
            g_pCtrl->business_width, g_pCtrl->business_height, has_imported_source ? nullptr : imgData,
            has_imported_source ? std::move(source_owner) : std::shared_ptr<void>{});
        if (!has_imported_source)
        {
            /* 无 DMA-BUF 时只保留原始字节，不在回调里做 BGR/缩放。 */
            const size_t source_bytes = imgDesc.dataSize > 0
                                            ? static_cast<size_t>(imgDesc.dataSize)
                                            : raw_frame_byte_size(fmt_int, imgDesc.horStride, imgDesc.verStride);
            if (!raw_frame.lazy_frame->retain_borrowed_source(source_bytes))
                raw_frame.lazy_frame.reset();
        }
    }

    if (manual_capture && raw_frame.lazy_frame)
    {
        auto frame = raw_frame.lazy_frame;
        remote_dataset_manual_frame(ch, current_frame_seq, frame_unix_ms,
                                    static_cast<size_t>(imgDesc.width) * imgDesc.height * 3, [frame]() {
                                        const auto image = frame->source_frame();
                                        return image ? image->clone() : cv::Mat{};
                                    });
    }

    /* ---- 分析任务优先入队 ----
     * NPU 与传统 CV 都在预览整帧拷贝之前发布，可与后续显示处理重叠执行。 */
    if (will_process && infer_enabled)
    {
        const int enq_ret = inference_process_source(
            ch, imgData, imgDesc.fd, imgDesc.width, imgDesc.height, fmt_int, imgDesc.horStride, imgDesc.verStride,
            current_frame_seq, raw_frame.frame_steady_ms, raw_frame.frame_unix_ms, raw_frame.video_time_ms,
            retain_frame_source_buffer(imgDesc.source_buffer), raw_frame.activity);
        if (enq_ret > 0)
        {
            g_feed[ch].enq++;
            if (enq_ret > 1)
                g_feed[ch].replace += static_cast<uint64_t>(enq_ret - 1);
        }
        else
        {
            g_feed[ch].drop++;
            if (throttle_period_us > 0)
            {
                pthread_mutex_lock(&g_feed_mtx);
                g_feed[ch].next_due_us = frame_steady_us + throttle_period_us / 2ULL;
                pthread_mutex_unlock(&g_feed_mtx);
            }
        }
    }
    else if (will_process && raw_frame.lazy_frame)
        traditional_logic_publish(ch, std::move(raw_frame), current_frame_seq);

    /* ---- 推入显示队列（单槽覆盖，始终展示最新解码帧）----
     * HDMI 常开；纯 RTSP 模式只在存在实际客户端时合成，空闲期间不做整帧复制、缩放和叠加绘制。 */
    const bool preview_consumer_active =
        app_ctrl_get_enable_disp() ||
        (app_ctrl_get_enable_rtsp() && (rtsp_streamer_has_active_client() || rtsp_streamer_has_channel_client(ch)));
    bool preview_due = false;
    if (preview_consumer_active)
    {
        const uint64_t now_us = frame_steady_us;
        const bool preview_restarted = g_feed[ch].preview_token_ts_us == 0;
        if (preview_restarted)
        {
            g_feed[ch].preview_token_ts_us = now_us;
            g_feed[ch].preview_tokens = 1.0;

            DisplayQueue &dq = g_display_queues[ch];
            pthread_mutex_lock(&dq.mtx);
            dq.reset_fps_pending = true;
            pthread_mutex_unlock(&dq.mtx);
        }
        else
        {
            const uint64_t elapsed_us =
                now_us >= g_feed[ch].preview_token_ts_us ? now_us - g_feed[ch].preview_token_ts_us : 0;
            g_feed[ch].preview_token_ts_us = now_us;
            const double refill = static_cast<double>(elapsed_us) * constants::PREVIEW_MAX_FPS / 1000000.0;
            g_feed[ch].preview_tokens = std::min(2.0, g_feed[ch].preview_tokens + refill);
        }

        if (g_feed[ch].preview_tokens >= 1.0)
        {
            g_feed[ch].preview_tokens -= 1.0;
            preview_due = true;
        }
    }
    else
    {
        g_feed[ch].preview_token_ts_us = 0;
        g_feed[ch].preview_tokens = 1.0;
    }

    if (preview_due && g_pCtrl->pDispBuffer && *g_pCtrl->pDispBuffer && imgData)
    {
        const size_t data_size = raw_frame_byte_size(fmt_int, imgDesc.horStride, imgDesc.verStride);
        if (data_size > 0)
        {
            DisplayQueue &dq = g_display_queues[ch];
            uint8_t *dst = dq.pool.back_buf(data_size);
            if (dst)
            {
                memcpy(dst, imgData, data_size);
                pthread_mutex_lock(&dq.mtx);
                dq.task.chnId = ch;
                dq.task.srcFmt = fmt_int;
                dq.task.srcWidth = imgDesc.width;
                dq.task.srcHeight = imgDesc.height;
                dq.task.srcHStride = imgDesc.horStride;
                dq.task.srcVStride = imgDesc.verStride;
                dq.pool.publish();
                dq.has_task = 1;
                pthread_mutex_unlock(&dq.mtx);
                pthread_cond_signal(&dq.cv);
            }
        }
    }

    /* ---- 统计 recv ---- */
    g_feed[ch].recv++;

    /* ---- 周期性统计日志：所有数量和输入/入队速率来自同一实际窗口 ---- */
    const uint64_t now_ms = frame_steady_ms;
    const uint64_t elapsed_ms = now_ms - g_feed[ch].log_last_ms;
    if (elapsed_ms >= FEED_LOG_WINDOW_MS)
    {
        g_feed[ch].log_last_ms = now_ms;
        const FeedStats &feed = g_feed[ch];
        const double seconds = static_cast<double>(elapsed_ms) / 1000.0;
        const uint64_t attempts = feed.enq + feed.drop;
        const double fail_rate = attempts ? 100.0 * feed.drop / attempts : 0.0;
        if (app_ctrl_get_performance_display())
        {
            log_printf_threadsafe("[Feed][ch%02d] window=%.3fs recv=%llu recv_fps=%.2f "
                                  "throttle_skip=%llu enq=%llu enq_fps=%.2f pending_discard=%llu "
                                  "enqueue_fail=%llu(%.1f%%) | render_fps_1s=%.1f infer_fps_1s=%.1f\n",
                                  ch, seconds, (unsigned long long)feed.recv, feed.recv / seconds,
                                  (unsigned long long)feed.throttle, (unsigned long long)feed.enq, feed.enq / seconds,
                                  (unsigned long long)feed.replace, (unsigned long long)feed.drop, fail_rate,
                                  app_ctrl_get_disp_fps(ch), inference_get_infer_fps(ch));
        }
        g_feed[ch].recv = g_feed[ch].enq = g_feed[ch].drop = g_feed[ch].replace = g_feed[ch].throttle = 0;
    }

    return 0;
}
