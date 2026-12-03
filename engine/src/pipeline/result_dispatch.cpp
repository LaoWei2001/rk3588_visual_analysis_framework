/**
 * @file result_dispatch.cpp
 * @brief NPU 推理结果分发线程
 *
 * pipeline_dispatch_worker 由 main 通过 pthread_create 启动，每推理通道一个。
 *
 * 数据流：
 *   infer_worker (NPU) → channel_results[chnId] + cv signal
 *   → inference_wait_result (阻塞等待) → inference_take_results (原子取惰性帧引用+框)
 *   → process_channel_results → invoke_channel_logic → event_report
 *
 * 帧匹配保证（此文件不涉及）：
 *   inference_take_results 在同一把锁下原子取出 LazyVideoFrame 与检测框，
 *   二者必定来自同一 frame_seq。Logic 真正调用取帧函数时才生成 BGR。
 */

#include <cstdio>
#include <memory>
#include <pthread.h>
#include <utility>
#include <vector>

#include "application/runtime/runtime_status.h"
#include "application/runtime/service_watchdog.h"
#include "common/logging.h"
#include "common/pthread_lock.h"
#include "frame_transform.h"
#include "pipeline_internal.h"
#include "vision/inference/inference_engine.h"
#include <exception>

/* 帧匹配诊断日志节流（每通道约 2 秒一次，由 performance_display 开关控制）*/
static uint64_t g_sync_dbg_last_ms[MAX_CHANNEL_NUM] = {0};
static constexpr uint64_t SYNC_DBG_WINDOW_MS = 2000;

extern "C" void *pipeline_dispatch_worker(void *arg)
try
{
    const int chnId = (int)(intptr_t)arg;
    service_watchdog::Progress watchdog_progress("result dispatch", chnId);

    while (g_dispatch_running.load())
    {
        service_watchdog::Scope watchdog_scope(watchdog_progress);
        /* 阻塞等待 NPU 完成通知（100ms 超时，防止退出时卡住）*/
        const int ready = inference_wait_result(chnId, 100);
        if (!g_dispatch_running.load())
            break;
        if (!ready)
            continue;

        /* 原子取出检测框与产生它的惰性帧引用（同一把锁、同一 seq）*/
        std::vector<AlgoResult> current_results;
        std::shared_ptr<LazyVideoFrame> lazy_frame;
        int64_t result_frame_id = 0;
        uint64_t result_frame_steady_ms = 0;
        uint64_t result_frame_unix_ms = 0;
        int64_t result_video_time_ms = -1;
        std::shared_ptr<FrameActivity> activity;
        const int has_new =
            inference_take_results(chnId, current_results, lazy_frame, result_frame_id, result_frame_steady_ms,
                                   result_frame_unix_ms, result_video_time_ms, activity);
        if (!has_new)
            continue;

        /* 组装与推理结果严格同帧的帧引用及元信息。 */
        ChannelRawFrame raw;
        raw.lazy_frame = std::move(lazy_frame);
        raw.video_time_ms = result_video_time_ms;
        raw.activity = std::move(activity);
        if (raw.lazy_frame)
        {
            raw.width = raw.lazy_frame->source_width();
            raw.height = raw.lazy_frame->source_height();
        }
        int64_t accept_after_seq = 0;
        {
            pthread_mutex_lock(&g_pCtrl->chn_mtx[chnId]);
            if (raw.width <= 0)
                raw.width = g_pCtrl->channels_state[chnId].src_w_now;
            if (raw.height <= 0)
                raw.height = g_pCtrl->channels_state[chnId].src_h_now;
            raw.frame_steady_ms = result_frame_steady_ms;
            raw.frame_unix_ms = result_frame_unix_ms;
            accept_after_seq = g_pCtrl->channels_state[chnId].accept_results_after_seq;
            pthread_mutex_unlock(&g_pCtrl->chn_mtx[chnId]);
        }

        /* seek/换源之前已进入 NPU 的任务可能在复位后才返回。帧序号屏障保证
         * 这些旧结果不会重新写回刚清空的 Logic、跟踪器和显示状态。 */
        if (result_frame_id <= accept_after_seq)
            continue;

        /* 串行化同通道的 process_channel_results 调用
         * （与 traditional logic worker 在推理开关切换期间互斥）*/
        const size_t result_count = current_results.size();
        const uint64_t process_begin_ms = steady_now_ms();
        {
            PthreadLock process_lock(g_process_mtx[chnId]);
            process_channel_results(chnId, raw, &current_results, result_frame_id);
        }

        /* lag_frames 是输入序号差；age_ms 是从输入到业务处理结束的本机耗时。 */
        const uint64_t dbg_now = steady_now_ms();
        if (dbg_now - g_sync_dbg_last_ms[chnId] >= SYNC_DBG_WINDOW_MS)
        {
            g_sync_dbg_last_ms[chnId] = dbg_now;
            pthread_mutex_lock(&g_pCtrl->chn_mtx[chnId]);
            const int64_t input_seq_now = g_pCtrl->channels_state[chnId].input_frame_seq;
            pthread_mutex_unlock(&g_pCtrl->chn_mtx[chnId]);
            const int64_t age_ms = result_frame_steady_ms && dbg_now >= result_frame_steady_ms
                                       ? static_cast<int64_t>(dbg_now - result_frame_steady_ms)
                                       : -1;
            DBG_PRINT("[FrameSync][ch%02d] result_seq=%lld input_seq=%lld lag_frames=%lld "
                      "age_ms=%lld dispatch_ms=%llu results=%zu\n",
                      chnId, (long long)result_frame_id, (long long)input_seq_now,
                      (long long)(input_seq_now - result_frame_id), (long long)age_ms,
                      (unsigned long long)(dbg_now - process_begin_ms), result_count);
        }
    }

    return nullptr;
}
catch (const std::exception &error)
{
    app_ctrl_worker_failed(static_cast<int>(reinterpret_cast<intptr_t>(arg)), "推理结果处理", error.what());
    return nullptr;
}
catch (...)
{
    app_ctrl_worker_failed(static_cast<int>(reinterpret_cast<intptr_t>(arg)), "推理结果处理", "未知异常");
    return nullptr;
}
