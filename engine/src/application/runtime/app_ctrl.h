/**
 * @file app_ctrl.h
 * @brief 应用全局控制块 — 仿海康 H9 HIKFLOW_DEMO_CTRL 风格设计
 *
 * 设计参照: hikflow_demo_priv.h 中 _HIKFLOW_DEMO_CTRL_ 的分区段组织方式
 *
 * 线程一览 (全部在 main 中 pthread_create / pthread_join):
 *   1. config_monitor_thread   — 配置文件热加载监控
 *   2. fd_monitor_thread       — fd 使用量监控
 *   3. capture_bus_thread[N]   — GStreamer bus 监听 + 重连 (DecChannel 内部)
 *   4. display_worker[N]       — 异步显示 RGA + framebuffer
 *   5. dispatch_worker[N]      — NPU 结果分发 + channel_logic
 *   6. infer_worker[N]         — NPU 推理 (inference_engine 内部)
 *   7. global_logic[N]         — 跨通道全局逻辑（通道发布唤醒 + 周期兜底）
 *   8. alarm/event workers     — 告警落盘与事件录像（各模块内部管理）
 */

#pragma once
#include "logic/logic_outputs.h"
#include <coordinates.h>
#include <runtime.h>
#include <snapshot.h>

#include "application/config/config.h"
#include "application/runtime/publication_signal.h"
#include "common/frame_activity.h"
#include "common/performance_metrics.h"
#include "media/display/display.h"
#include <atomic>
#include <channel.h>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <opencv2/opencv.hpp>
#include <parameters.h>
#include <pthread.h>
#include <string>
#include <vector>

class DecChannel; /* 前置声明, 底层 C++ 类型 */
class LazyVideoFrame;

/*======================== 魔数 ========================*/
#define APP_CTRL_MAGIC 0x524B3358U /* "RK3X" */

/*================================================================
 * 通道在线状态枚举
 *================================================================*/
/**
 * 状态转移: 捕获线程检测到断流时进入 CH_OFFLINE，恢复首帧时进入 CH_ONLINE。
 * 写操作由 pipeline_channel_offline / pipeline_channel_online 持 chn_mtx 完成；
 * 读操作由通道快照接口持同一把锁完成。
 */
/*================================================================
 * 通道原始帧 — 仅供 pipeline 内部传递
 *================================================================*/
struct ChannelRawFrame
{
    int width = 0;
    int height = 0;
    /* 同一业务帧进入 pipeline_submit_frame 时采集的双时钟；异步 NPU 路径随任务原样透传。 */
    uint64_t frame_steady_ms = 0;
    uint64_t frame_unix_ms = 0;
    int64_t video_time_ms = -1; // 当前文件帧的位置；随同一帧传递，不能使用系统时间兜底。
    std::shared_ptr<LazyVideoFrame> lazy_frame;
    std::shared_ptr<FrameActivity> activity;
};

/*================================================================
 * 不可变运行配置快照
 *================================================================*/
/**
 * 配置热更新只在框架层构造并整体发布此快照。逐帧处理拿到 shared_ptr 后，
 * 本帧看到的 ChannelConfig / ROI / 全局参数始终来自同一 generation，
 * 不会在业务 logic 执行过程中被原地修改。
 *
 * ChannelContext 的公开字段保持不变：框架仍向上层提供
 * ctx->config / ctx->rois，上层 logic 无需感知此类型。
 */
struct AppRuntimeSnapshot
{
    AppConfig config;
    std::vector<RoiZone> roi_zones[MAX_CHANNEL_NUM];
    LogicParameterSet logic_parameters[MAX_CHANNEL_NUM];
    int channel_config_index[MAX_CHANNEL_NUM]{};
    uint64_t generation = 0;
};

/* 每次发布创建一次；轻量快照持有引用，取证时无需重新读取通道最新状态。 */
struct ChannelPublicationMedia
{
    std::shared_ptr<LazyVideoFrame> frame;
    std::vector<AlgoResult> results;
    std::vector<DrawCommand> commands;
    std::shared_ptr<const AppRuntimeSnapshot> runtime;
};

/*================================================================
 * 通道运行时状态
 *================================================================*/
struct ChannelState
{
    // 文件控制请求只在 chn_mtx 下写入；由采集器自己的 bus 线程执行。
    vision::FilePlaybackStatus file_playback;
    uint64_t playback_request = 0;
    int64_t playback_seek_ms = -1;
    std::function<void()> playback_wakeup; // 持有独立通知对象，不借用采集器指针。
    std::shared_ptr<std::atomic<unsigned>> pending_analysis = std::make_shared<std::atomic<unsigned>>(0);
    int64_t published_video_time_ms = -1;
    uint64_t file_timeline = 0;
    /* 图像由 display_worker 独占；计数器内部同步，查询会自动淘汰过期样本。 */
    cv::Mat tile_staging;
    vision::OverlayCache performance_overlay; /* FPS 底部背景，仅在显示性能文字时缓存 */
    FrameRateCounter preview_rate;

    /* 由 chn_mtx[chnId] 保护 */
    vision::VideoChannelState capture_state = vision::VideoChannelState::Connecting;
    uint64_t received_frames = 0;
    uint64_t last_input_steady_ms = 0;
    float network_rtt_ms = -1.0f; // ICMP 往返毫秒数；未知为 -1，由 chn_mtx 保护。
    char capture_error[512]{};
    ChannelOnlineState online_state = CH_ONLINE; /*!< 当前在线状态 */
    uint64_t offline_ts_ms = 0;                  /*!< 最近一次离线时刻 */
    uint64_t online_ts_ms = 0;                   /*!< 最近一次上线时刻 */
    std::vector<AlgoResult> last_results;
    int64_t published_frame_seq = 0; /* last_results/last_lazy_frame 对应的帧序号 */
    uint64_t publication_seq = 0;    /* 每次对外发布可观察状态时递增，永不因断流/热更新重置 */
    uint64_t published_steady_ms = 0;
    uint64_t frame_steady_ms = 0;
    uint64_t frame_unix_ms = 0;
    uint64_t published_config_generation = 0;
    std::shared_ptr<const AppRuntimeSnapshot> published_runtime;
    int published_infer_enabled = 0;
    int published_src_width = 0;
    int published_src_height = 0;
    int64_t published_logic_frame_id = 0;
    int src_w_now = 0; /* 当前解码源分辨率(frame_inlet 写，ChannelContext 元信息读取) */
    int src_h_now = 0;
    std::vector<DrawCommand> draw_cmds;
    /* 全局 Logic 按实例写入的跨通道叠加层。与通道自身 draw_cmds 分开保存，
     * 防止逐帧通道 Logic 提交时覆盖全局场景状态。由 chn_mtx 保护。 */
    std::map<std::string, std::vector<DrawCommand>> global_draw_cmds_by_owner;
    std::shared_ptr<void> logic_state;
    /* 每个业务帧只生成一份不可变变量表；所有全局 Logic 共享读取，不再逐实例复制。 */
    std::shared_ptr<const LogicOutputSet> logic_outputs = empty_logic_output_snapshot();
    std::shared_ptr<LazyVideoFrame> last_lazy_frame;
    std::shared_ptr<const ChannelPublicationMedia> published_media;
    cv::Mat logic_display_frame; /* Logic 输出的任意尺寸 BGR 显示底图；空=不覆盖，显示走实时采集帧 */
    uint64_t logic_display_ts_ms = 0; /* 上面那帧的产生时刻(steady ms)，显示端据此判新鲜度，过期回退实时帧 */
    int64_t logic_frame_id = 0;
    int64_t input_frame_seq = 0;
    /* 断流、换源或文件 seek 后，仅接受此序号之后产生的推理结果。 */
    int64_t accept_results_after_seq = 0;
    uint64_t last_logic_ts_ms = 0;

    /* 推理运行时开关: 1=按 config 正常推理; 0=本通道强制跳过NPU推理(画面正常显示)。
     * 由系统级动作 infer_toggle 控制, logic_control 线程写, frame_inlet 线程读。 */
    int infer_runtime_enable = 1;

    /** 调用方必须持有本通道 chn_mtx。 */
    void append_global_draw_commands(std::vector<DrawCommand> *out) const
    {
        if (!out)
            return;
        for (const auto &entry : global_draw_cmds_by_owner)
            out->insert(out->end(), entry.second.begin(), entry.second.end());
    }

    /** 调用方必须持有本通道 chn_mtx；用于统一提交对全局算法可见的新版本。 */
    void commit_publication(const std::shared_ptr<const AppRuntimeSnapshot> &runtime, uint64_t commit_steady_ms,
                            uint64_t source_steady_ms, uint64_t source_unix_ms, int infer_enabled, int source_width = 0,
                            int source_height = 0)
    {
        ++publication_seq;
        published_steady_ms = commit_steady_ms;
        frame_steady_ms = source_steady_ms;
        frame_unix_ms = source_unix_ms;
        published_runtime = runtime;
        published_config_generation = runtime ? runtime->generation : 0;
        published_infer_enabled = infer_enabled ? 1 : 0;
        published_src_width = source_width > 0 ? source_width : src_w_now;
        published_src_height = source_height > 0 ? source_height : src_h_now;
        published_logic_frame_id = logic_frame_id;
        if (!last_lazy_frame)
            published_media.reset();
        publication_signal_notify();
    }
};

/* 只从固定 publication 物化图片；不会查询当前通道或借用后续帧。 */
int app_ctrl_materialize_channel_frame_snapshot(const ChannelLogicSnapshot &snapshot, ChannelFrameSnapshot *out);

/*================================================================
 * 全局控制块 — 仿 H9 HIKFLOW_DEMO_CTRL 分区段设计
 *================================================================*/
#define APP_CTRL_MAX_CAPTURERS MAX_CHANNEL_NUM

struct APP_CTRL
{
    /*!< 0. 有效性校验 */
    unsigned int magic; /*!< 魔数 APP_CTRL_MAGIC, 运行时校验 */

    /*!< 1. 全局参数 */
    int b_init;       /*!< 初始化完成标志 */
    AppConfig config; /*!< 全局配置 (JSON 解析结果) */
    /* 逐帧线程只读此不可变快照；使用 atomic_load/store(shared_ptr) 发布。 */
    std::shared_ptr<const AppRuntimeSnapshot> runtime_snapshot;
    uint64_t config_generation = 1;

    /*!< 2. 显示子系统 */
    Display_t dispDesc;                        /*!< 显示窗口描述符 */
    char **pDispBuffer;                        /*!< 双缓冲指针 (front buffer) */
    std::atomic<bool> disp_thread_exit{false}; /*!< 显示线程退出标志 */

    /*!< 3. 采集子系统 */
    DecChannel *capturers[APP_CTRL_MAX_CAPTURERS]; /*!< 采集器句柄 */
    int capturer_count;                            /*!< 有效采集器数量 */

    /*!< 4. 推理子系统 */
    int business_width = business_coordinates::WIDTH;   /*!< 业务坐标宽度 */
    int business_height = business_coordinates::HEIGHT; /*!< 业务坐标高度；与 NPU 输入独立 */

    /*!< 5. 通道运行时状态 (索引=通道号) */
    ChannelState channels_state[MAX_CHANNEL_NUM]; /*!< 每通道独立状态 */

    /*!< 6. pthread 同步原语 */
    pthread_rwlock_t mtx;                     /*!< 配置读写锁 (保护 config) */
    pthread_mutex_t cv_config_mtx;            /*!< 配合 cv_config 的互斥锁 */
    pthread_cond_t cv_config;                 /*!< 配置监控线程条件变量 */
    pthread_mutex_t capturer_mtx;             /*!< 保护 capturers 热切换与播放控制并发访问 */
    pthread_mutex_t chn_mtx[MAX_CHANNEL_NUM]; /*!< 通道独立锁 */
    std::atomic<bool> isRunning{false};       /*!< 全局运行标志: false=退出 */
    std::mutex failure_mutex;
    bool worker_failed = false; // failure_mutex 保护；错误路径不分配内存。
    char worker_error[512]{};

    /*!< 7. 线程句柄 (main 中 pthread_create 填充) */
    pthread_t config_monitor_tid; /*!< 配置热加载监控线程 */
    pthread_t fd_monitor_tid;     /*!< fd 使用量监控线程 */

    /*!< 8. 配置热加载与线程退出标志 */
    uint64_t configLastMtime;                     /*!< 配置文件上次修改时间 */
    std::atomic<bool> config_monitor_exit{false}; /*!< 配置监控线程退出标志 */
    std::atomic<bool> fd_monitor_exit{false};     /*!< fd 监控线程退出标志 */
};

/*======================== 全局指针 ========================*/
extern APP_CTRL *g_pCtrl;

/*======================== 生命周期接口 ========================*/
#ifdef __cplusplus
extern "C"
{
#endif

    int app_ctrl_init(const char *cfgPath);
    /** 仅发出停止请求并唤醒等待者；所有线程仍须由创建者 join。 */
    void app_ctrl_request_stop(void);
    void app_ctrl_deinit(void);

    /* 单一通道身份查询。channel_id 始终等于 config.channels[].id。 */
    int app_ctrl_has_channel(int channel_id);
    int app_ctrl_get_channel_display_order(int channel_id);

    std::shared_ptr<const AppRuntimeSnapshot> app_ctrl_get_runtime_snapshot(void);
    std::shared_ptr<const AppRuntimeSnapshot> app_ctrl_build_runtime_snapshot(const AppConfig &config, int input_w,
                                                                              int input_h, uint64_t generation);
    void app_ctrl_store_runtime_snapshot(const std::shared_ptr<const AppRuntimeSnapshot> &snapshot);
    const ChannelConfig *app_ctrl_runtime_channel_config(const std::shared_ptr<const AppRuntimeSnapshot> &snapshot,
                                                         int channel_id);
    const std::vector<RoiZone> *app_ctrl_runtime_channel_rois(const std::shared_ptr<const AppRuntimeSnapshot> &snapshot,
                                                              int channel_id);
    const LogicParameterSet *app_ctrl_runtime_logic_parameters(
        const std::shared_ptr<const AppRuntimeSnapshot> &snapshot, int channel_id);

struct SrcCfg_t;

    /*======================== 通道数据查询 (线程安全) ========================*/
    float app_ctrl_get_disp_fps(int chnId);

    SrcCfg_t app_ctrl_make_source_cfg(const StreamConfig &stream);

    std::string app_ctrl_get_logic_name(int chnId);

    int app_ctrl_get_channel_logic_snapshot(int chnId, ChannelLogicSnapshot *out);
    int app_ctrl_get_channel_frame_snapshot(int chnId, ChannelFrameSnapshot *out);
    void app_ctrl_set_global_draw_commands(int chnId, const std::string &owner,
                                           const std::vector<DrawCommand> &commands);
    void app_ctrl_clear_global_draw_commands(int chnId, const std::string &owner);
    void app_ctrl_clear_all_global_draw_commands(const std::string &owner);

    /*======================== 不可变运行快照属性 ========================*/
    int app_ctrl_get_chn_nums(void);
    int app_ctrl_get_enable_disp(void);
    int app_ctrl_get_enable_rtsp(void);
    int app_ctrl_get_disp_width(void);
    int app_ctrl_get_disp_height(void);
    int app_ctrl_get_tile_cols(void);
    int app_ctrl_get_tile_rows(void);
    int app_ctrl_get_performance_display(void);

#ifdef __cplusplus
}
#endif
