# 本地源码相对 GitHub 最新提交改动说明

## 1. 对比基线与总体规模

- **远端仓库**：`https://github.com/LaoWei2001/rk3588_visual_analysis_framework`
- **远端最新提交（`main`）**：`fac438f09a0d5cc99fa0557b2c8e1b1b52c2832d`（`2026-11-26 10:59:21 +0800`，提交说明：`2026/11/26 支持在源码或离线包安装时指定Web端口`）
- **本地 `HEAD`**：同样位于 `fac438f`（远端无超前提交，全部差异均位于本地工作区）
- **差异统计**：
  - 已跟踪文件修改：**136 个文件**（`+2,762` 行 / `-3,014` 行，净减少 **252 行**；其中 `engine/` 净减少 **485 行**）
  - 新增未跟踪文件/目录：**10 项**（详见文末清单）

---

## 2. 公共视觉 SDK 解耦与易用性增强

围绕“允许外部程序脱离视频流、`VideoRuntime` 与 `ChannelContext` 自由调用 SDK 能力，同时保持实时视频主程序零额外开销”进行了系统改造：

### 2.1 拆出纯 CPU 渲染库 `Vision::Rendering`
- 新增 [engine/cmake/Rendering.cmake](../../engine/cmake/Rendering.cmake)，将 `result_renderer.cpp`、`mask_blend.cpp`、`text_overlay.cpp` 从 `vision_inference` 中拆出为独立静态库 `vision_rendering`（别名 `Vision::Rendering`）。
- `Vision::Rendering` 仅依赖 `Vision::SDK`、OpenCV 与 `Threads`，不再绑定 `rga` 和 `rknnrt_vendor`；[engine/CMakeLists.txt](../../engine/CMakeLists.txt) 与 [engine/cmake/Inference.cmake](../../engine/cmake/Inference.cmake) 通过 `PUBLIC` 传递链接保持上层 `Vision::Inference`、`Vision::Analysis`、`Vision::Runtime` 完全兼容。

### 2.2 绘图与渲染接口双轨化
- **[engine/include/drawing.h](../../engine/include/drawing.h)**：
  - **直接绘制到自有图像（`cv::Mat &`）**：新增 `draw_rect`、`draw_circle`、`draw_line`、`draw_text`、`draw_polyline`、`draw_poly_filled` 的 `cv::Mat &` 重载，直接按目标图像像素坐标原地绘制，完整支持半透明 `alpha`、中英文、文字描边 `shadow_enabled` 与右对齐 `align_right`。
  - **绘制到指令列表（`std::vector<DrawCommand> &`）**：新增同名内联重载，支持脱离 `ChannelContext` 收集绘图命令。
  - **对齐 `draw_text` 签名**：为 `draw_text(ChannelContext *, ...)` 与 `draw_text(cv::Mat &, ...)` 同时提供 `const char *` 与 `const std::string &` 重载并补齐 `align_right` 参数，调用方无需再频繁手写 `.c_str()`。
- **[engine/include/rendering.h](../../engine/include/rendering.h)**：
  - 新增 `vision::render_commands(cv::Mat &bgr, const std::vector<DrawCommand> &commands, ...)`，无需手工拼装 `OverlayOptions` 或启动 `LogicSession` 即可把业务绘图指令缩放渲染到任意尺寸图像。

### 2.3 纯数据目标筛选、ROI 查询与坐标换算
- **[engine/include/results.h](../../engine/include/results.h)** & **[engine/src/logic/target_query.cpp](../../engine/src/logic/target_query.cpp)**：
  - 新增带复用输出容器 `std::vector<const AlgoResult *> &matches` 的 `vision::query_targets()` 重载（`ChannelContext::query_targets()` 同步支持），单次遍历即可拿到全部命中目标指针，零额外堆分配。
  - 新增脱离 `ChannelContext` 的 `vision::roi_find()`、`vision::roi_contains()`（新增 `TargetAnchor` 锚点参数，`::roi_contains(ctx, ...)` 同步支持）、`vision::find_segmentation_result()` 与 `vision::find_depth_result()`。
- **[engine/include/coordinates.h](../../engine/include/coordinates.h)**：
  - 新增 `business_coordinates::to_source_point()`、`to_source_rect()`、`to_business_point()`、`to_business_rect()`，统一 `640×640` 业务坐标与任意原图分辨率之间的换算。

### 2.4 参数读取、事件值构造、移动语义与独立示例
- **类型化参数访问**（[channel.h](../../engine/include/channel.h)、[global.h](../../engine/include/global.h)、[parameters.h](../../engine/include/parameters.h)、[channel_context.cpp](../../engine/src/logic/channel_context.cpp)、[logic_parameters.cpp](../../engine/src/logic/logic_parameters.cpp)）：
  - 新增严格读取接口 `read_param_float/int/bool/string/json()`（底层 `LogicParameterSet::try_get_*()`），缺失或类型不符时返回 `false` 且不修改输出变量；
  - 新增带调用方指定默认值的 `param_float/int/bool/string/json(key, fallback)` 重载。
- **事件字段防误用**（[events.h](../../engine/include/events.h)）：
  - `EventValue` 新增 `explicit EventValue(const char *value, Type type = STRING)`，消除 C 字符串字面量意外隐式匹配 `EventValue(bool)` 的隐患。
- **会话与跟踪器移动语义**（[tracker.h](../../engine/include/tracker.h)、[bytetrack.h](../../engine/include/bytetrack.h)、[inference.h](../../engine/include/inference.h)、[logic_session.h](../../engine/include/logic_session.h)）：
  - 为 `Tracker`、`ByteTracker`、`ImageInferenceSession`、`LogicSession` 补齐 `noexcept` 移动构造与移动赋值，便于外部程序用 `std::vector` 等容器动态管理多路实例。
- **通道快照补充流信息**（[snapshot.h](../../engine/include/snapshot.h)、[app_ctrl.cpp](../../engine/src/application/runtime/app_ctrl.cpp)）：
  - `ChannelLogicSnapshot` 新增 `src_type` 与 `stream_url`，供全局逻辑按通道源类型处理联动与上报。
- **新增独立组合示例与测试**：
  - 新增 [engine/sdk_standalone_tests/free_compose/main.cpp](../../engine/sdk_standalone_tests/free_compose/main.cpp)，演示不依赖 `VideoRuntime`、`LogicSession` 和 `DrawCommand` 直接完成 ROI 转换、跟踪、目标/深度筛选与 `cv::Mat` 绘图；同步更新 [engine/sdk_standalone_tests/README.md](../../engine/sdk_standalone_tests/README.md) 及 `engine/tests/sdk/`、`engine/tests/tracking/` 测试用例。

---

## 3. C++ 引擎核心去重与运行性能优化

在不改变对外协议的前提下，清除了引擎内部大量重复模板代码与热路径冗余开销：

- **多目标跟踪器公共层合并**：
  - 新增 [engine/src/vision/tracking/tracking_common.h](../../engine/src/vision/tracking/tracking_common.h)，统一封装 7 维卡尔曼滤波、框状态转换、IoU 计算与匈牙利匹配算法。
  - 重构 [tracker.cpp](../../engine/src/vision/tracking/tracker.cpp) 与 [bytetrack.cpp](../../engine/src/vision/tracking/bytetrack.cpp)，合计消除近 700 行重复代码，并修复 `ByteTracker::update()` 过滤低分框时保留同帧深度图结果的逻辑。
- **RKNN 零拷贝输入与张量查询统一**：
  - 新增 [rknn_zero_copy_input.h](../../engine/src/vision/models/yolo/rknn_zero_copy_input.h)、[rknn_query_utils.h](../../engine/src/vision/models/yolo/rknn_query_utils.h) 与 [depth_resize.h](../../engine/src/vision/models/zip-depth/depth_resize.h)。
  - 统一 `yolo.cpp`、`yolov8det.cpp`、`yolopose.cpp`、`yolo26pose.cpp`、`yoloseg.cpp`、`yolo26depth.cpp`、`zip_depth.cpp` 中的 RKNN DMA 输入内存分配、RGA 目标句柄预缓存以及输入/输出张量查询逻辑。
- **渲染、管线、配置与录像清理**：
  - 新增公共内部工具 [engine/src/common/json_utils.h](../../engine/src/common/json_utils.h) 与 [engine/src/common/time_utils.h](../../engine/src/common/time_utils.h)。
  - [result_renderer.cpp](../../engine/src/media/display/result_renderer.cpp)：抽离共享图元绘制函数（`render_rect_primitive` 等），供实时叠加层与 `cv::Mat` 直接绘图共用，保持 `thread_local` 临时缓冲零分配复用。
  - 精简 [config_validator.cpp](../../engine/src/application/config/config_validator.cpp)、[frame_inlet.cpp](../../engine/src/pipeline/frame_inlet.cpp)、[channel_pipeline.cpp](../../engine/src/pipeline/channel_pipeline.cpp)、[event_video_recorder.cpp](../../engine/src/media/recorder/event_video_recorder.cpp)、[rtsp_preview.cpp](../../engine/src/media/rtsp/rtsp_preview.cpp)、[app_ctrl.cpp](../../engine/src/application/runtime/app_ctrl.cpp) 等文件中的重复分支与多余拷贝。

---

## 4. 行车安全业务改进与公共层抽离

### 4.1 报警类型调整与 RTSP 摄像头 IP 上报
修改文件：[global_crane_safety_controller/logic.cpp](../../projects/global_modules/global_crane_safety_controller/logic.cpp)、[logic.json](../../projects/global_modules/global_crane_safety_controller/logic.json)、[http_alarm.json](../../projects/global_modules/global_crane_safety_controller/report_templates/http_alarm.json)、[weifu_hangche.json](../../projects/assets/weifu_hangche.json)。

1. **三类报警 `event_type` 更新**：
   - 吊钩歪拉斜吊：`crane_hook_outside` → `skewLifting`
   - 安全帽检测：`crane_still_no_helmet` → `helmetDetection`
   - 行车下方人员入侵：`crane_moving_intrusion` → `personIntrusion`
2. **按源类型附带摄像头 IP**：
   - 新增 `extract_rtsp_camera_ip()` 与统一的 `submit_alarm_event()`：仅当告警来源通道 `src_type == "rtsp"`、流地址为 `rtsp://` 或 `rtsps://` 且解析出的主机部分通过 `inet_pton` IPv4/IPv6 校验时，写入 `event_field("camera_ip", ...)`；本地视频文件（`file`）或 USB 摄像头（`usb`）不写入该字段。
   - `http_alarm.json` 新增可选映射 `"fields.camera_ip" -> "cameraIp"`（`"required": false`），非 RTSP 源上报时自动省略 `cameraIp` 字段；同步更新 `weifu_hangche.json` 中的 `contract_revision`。

### 4.2 行车四个通道模块代码去重
- 新增 [projects/common/crane_utils.h](../../projects/common/crane_utils.h)，提取标签切分、时间换算、描边状态文字绘制及确认/解除延时锁存通用实现，精简 `logic_crane_helmet`、`logic_crane_hook`、`logic_crane_hook_calibration`、`logic_crane_intrusion`、`logic_crane_motion` 各自的辅助头文件与逻辑代码。

---

## 5. PPE 防护与机台区域监测增强

- **[projects/modules/logic_ppe_guard/](../../projects/modules/logic_ppe_guard/logic.cpp)**（含 `logic.json`、`machine/presence.h`、`machine/example.json`、`machine/demo/*` 及新增说明文档 `项目说明_20261127.md`）：
  - 新增参数 `show_machine_zones`（控制平台、楼梯口、机台盲区线框及图例显示）与配套动态按钮动作 `machine_toggle_zones`。
  - 新增参数 `show_machine_foot_points`（控制平台人员脚底定位锚点显示）。
  - 新增参数 `platform_polygon` 与 `blind_polygon`，支持在未配置通道 ROI 时直接通过业务参数传入区域坐标，从而避免引擎默认绘制黄色 ROI 框。
- **[logic_ppe_compliance/logic.cpp](../../projects/modules/logic_ppe_compliance/logic.cpp)** & **[logic_ppe_yolov8s_v2/logic.cpp](../../projects/modules/logic_ppe_yolov8s_v2/logic.cpp)**：清理并统一参数读取方式。

---

## 6. Web 控制台、上传服务与构建工具优化

- **后台上传服务**（[services/framework/upload/event_outbox.py](../../services/framework/upload/event_outbox.py)）：
  - 新增 `_contracts_stamp()` 对 `connections.yaml` 与契约目录文件的 `(mtime_ns, size)` 做快照比对，配置未变化时跳过每轮空闲扫描的 YAML/JSON 磁盘重读。
- **清单生成工具**（[tools/build/generate_logics_catalog.py](../../tools/build/generate_logics_catalog.py)）：
  - 使用 `@lru_cache` 缓存模块 C++ 源码遍历结果，避免同一模块在注册宏、参数、输出和上报字段校验阶段重复读盘。
- **Web 后端路由**（`web_console/backend/routers/`）：
  - 在 `delivery_config.py`、`records.py`、`config_io.py`、`assets.py`、`logic_control.py`、`system_settings.py` 中将同步文件读写移入 `asyncio.to_thread()` 执行，避免阻塞 FastAPI 事件循环；同时为动态导入的程序包 `contracts.py` 模块增加缓存。
- **Web 前端**（`web_console/frontend/src/`）：
  - 新增公共工具 [formatBytes.ts](../../web_console/frontend/src/utils/formatBytes.ts)，消除多页面重复的字节单位格式化函数；
  - 优化 `useAutoSync.ts`、`LiveViewPage.tsx`、`ImageInferencePage.tsx`、`RecordsPage.tsx`、`VideoCapturePage.tsx` 及系统设置子组件的轮询与状态更新逻辑。

---

## 7. 新增未跟踪文件清单

提交代码（`git add`）前可按需核对以下本地新增项：

| 路径 | 用途说明 |
| --- | --- |
| [engine/cmake/Rendering.cmake](../../engine/cmake/Rendering.cmake) | 纯 CPU/OpenCV 渲染静态库 `Vision::Rendering` 构建定义 |
| [engine/sdk_standalone_tests/free_compose/main.cpp](../../engine/sdk_standalone_tests/free_compose/main.cpp) | 脱离视频流与 `LogicSession` 的 SDK 最简自由组合示例（同目录编译产物 `free_compose` 与 `free_compose-result.png` 请勿提交，可加进 `.gitignore`） |
| [engine/src/common/json_utils.h](../../engine/src/common/json_utils.h) | 引擎内部 cJSON 辅助工具头 |
| [engine/src/common/time_utils.h](../../engine/src/common/time_utils.h) | 引擎内部单调时钟/系统时钟辅助头 |
| [engine/src/vision/models/yolo/rknn_zero_copy_input.h](../../engine/src/vision/models/yolo/rknn_zero_copy_input.h) | RKNN RGB888 零拷贝输入内存与 RGA 句柄缓存公共实现 |
| [engine/src/vision/tracking/tracking_common.h](../../engine/src/vision/tracking/tracking_common.h) | SORT 与 ByteTrack 共用的卡尔曼滤波、IoU 与匈牙利匹配实现 |
| [projects/common/crane_utils.h](../../projects/common/crane_utils.h) | 行车系列模块共用的检测筛选、描边绘制与延时锁存工具 |
| [projects/modules/logic_ppe_guard/项目说明_20261127.md](../../projects/modules/logic_ppe_guard/%E9%A1%B9%E7%9B%AE%E8%AF%B4%E6%98%8E_20261127.md) | PPE 机台监测模块项目说明文档 |
| [web_console/frontend/src/utils/formatBytes.ts](../../web_console/frontend/src/utils/formatBytes.ts) | 前端通用字节容量格式化工具函数 |
| [docs/history/local-changes-summary.md](local-changes-summary.md) | 本文档（本地源码相对 GitHub 最新提交的改动汇总） |
