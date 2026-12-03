// 最简脱离视频流/ChannelContext 自由组合示例：
// 1. 纯数据 ROI 转换与查询 (make_roi_zones / roi_find / roi_contains)
// 2. 独立跟踪与多目标/深度筛选 (ByteTracker / query_targets / find_depth_result)
// 3. 直接在 cv::Mat 上绘图 (draw_poly_filled / draw_polyline / draw_rect / draw_text)
#include <bytetrack.h>
#include <drawing.h>
#include <iostream>
#include <opencv2/imgcodecs.hpp>
#include <results.h>
#include <vector>

int main()
{
    // 1. 准备 ROI（归一化坐标 -> 640x640 像素坐标）
    RoiZoneConfig zone;
    zone.name = "work_area";
    zone.polygon = {{0.15, 0.15}, {0.85, 0.15}, {0.85, 0.85}, {0.15, 0.85}};
    const std::vector<RoiZone> rois = vision::make_roi_zones({zone});
    const int roi_idx = vision::roi_find(&rois, "work_area");

    // 2. 构造模拟检测 + 深度结果并跟踪
    ByteTracker tracker(0.3f, 0.2f, 0.1f, 10, 2, 0.5f);
    std::vector<AlgoResult> results;
    for (int step = 0; step < 3; ++step)
    {
        AlgoResult p1;
        p1.label = "person";
        p1.score = 0.92f;
        p1.box = {180 + step * 10, 220, 60, 140};

        AlgoResult p2;
        p2.label = "person";
        p2.score = 0.81f;
        p2.box = {20, 20, 60, 140}; // ROI 外目标

        AlgoResult depth;
        depth.model_id = "depth";
        depth.depth_kind = DepthKind::Metric;
        depth.depth_map = cv::Mat(640, 640, CV_32FC1, cv::Scalar(3.2f));

        results = {p1, p2, depth};
        tracker.update(results);
    }

    // 3. 查询 ROI 内目标与深度结果
    TargetQuery query;
    query.labels = {"person"};
    query.min_score = 0.6f;
    query.roi = roi_idx;
    std::vector<const AlgoResult *> matches;
    const TargetQueryResult res = vision::query_targets(&results, &rois, query, matches);
    const AlgoResult *depth = vision::find_depth_result(&results, "depth");

    // 4. 不依赖 LogicSession / DrawCommand，直接在 cv::Mat 上绘制
    cv::Mat canvas(640, 640, CV_8UC3, cv::Scalar(36, 40, 46));
    draw_poly_filled(canvas, rois[roi_idx].polygon, cv::Scalar(0, 180, 0), 0.2);
    draw_polyline(canvas, rois[roi_idx].polygon, cv::Scalar(0, 220, 0), 2, 1.0, true);

    for (const AlgoResult *target : matches)
    {
        if (vision::roi_contains(&rois, target->box, roi_idx) != 1)
            continue;
        draw_rect(canvas, target->box, cv::Scalar(0, 0, 255), 2);
        const float dist = depth ? depth->depth_median(target->box) : 0.0f;
        const std::string tag = "ID=" + std::to_string(target->track_id) + " " + std::to_string(dist).substr(0, 4) + "m";
        draw_text(canvas, tag, {target->box.x, std::max(24, target->box.y - 6)}, cv::Scalar(0, 0, 255), 0.55, 1, true);
    }

    const std::string title =
        (text_overlay_available() ? "区域内人数: " : "in_roi=") + std::to_string(res.count);
    draw_text(canvas, title, {620, 36}, cv::Scalar(255, 255, 255), 0.65, 1, true, cv::Scalar(0, 0, 0), 2, true);

    if (!cv::imwrite("free_compose-result.png", canvas))
        return 1;

    std::cout << "free_compose ok: count=" << res.count << ", output=free_compose-result.png\n";
    return 0;
}
