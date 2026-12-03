/**
 * @file tracker.cpp
 * @brief SORT (Simple Online Realtime Tracking) 标准实现
 */
#include "tracking_common.h"
#include <tracker.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

using namespace vision::tracking;

struct Tracker::Impl
{
    float tracker_iou_thresh = 0.3f;
    int tracker_max_miss = 10;
    int tracker_min_hits = 3;
    int next_track_id = 1;
    std::vector<TrackEntry> tracks;
    HungarianWorkspace workspace;
    std::vector<int> track_assignment;
    std::vector<unsigned char> det_matched;
    std::vector<size_t> all_tracks;
    std::vector<size_t> all_dets;
    std::vector<size_t> recovery_tracks;
    std::vector<size_t> recovery_dets;
    cv::Mat meas = cv::Mat::zeros(4, 1, CV_32F);

    void update(std::vector<AlgoResult> &dets)
    {
        for (auto &det : dets)
            det.track_id = -1;

        predict_tracks(tracks);
        if (dets.empty())
        {
            prune();
            return;
        }

        const size_t track_count = tracks.size();
        const size_t det_count = dets.size();
        track_assignment.assign(track_count, -1);
        det_matched.assign(det_count, 0);

        all_tracks.resize(track_count);
        all_dets.resize(det_count);
        std::iota(all_tracks.begin(), all_tracks.end(), 0U);
        std::iota(all_dets.begin(), all_dets.end(), 0U);

        // 第一阶段：严格 IoU 门控 + 全局最优匹配
        gated_assign(
            workspace, all_tracks, all_dets,
            [this, &dets](size_t i, size_t j) {
                if (!same_target_identity(tracks[i], dets[j]))
                    return MatchMetric{};
                const float iou = rect_iou(tracks[i].predicted_box, dets[j].box);
                return MatchMetric{iou >= tracker_iou_thresh, 1.0f - iou};
            },
            track_assignment, det_matched);

        // 第二阶段：已确认轨迹的运动恢复匹配
        recovery_tracks.clear();
        recovery_dets.clear();
        for (size_t i = 0; i < track_count; ++i)
            if (track_assignment[i] < 0 && tracks[i].confirmed)
                recovery_tracks.push_back(i);
        for (size_t j = 0; j < det_count; ++j)
            if (!det_matched[j] && !dets[j].is_depth() && dets[j].box.width > 0 && dets[j].box.height > 0)
                recovery_dets.push_back(j);

        gated_assign(
            workspace, recovery_tracks, recovery_dets,
            [this, &dets](size_t i, size_t j) {
                const TrackEntry &track = tracks[i];
                const cv::Rect_<float> &pred = track.predicted_box;
                const cv::Rect &det = dets[j].box;
                if (!same_target_identity(track, dets[j]) || pred.width <= 0.0f || pred.height <= 0.0f)
                    return MatchMetric{};

                const float pred_area = pred.width * pred.height;
                const float det_area = static_cast<float>(det.width) * static_cast<float>(det.height);
                const float area_ratio = std::max(pred_area, det_area) / std::max(std::min(pred_area, det_area), 1.0f);
                const float pred_aspect = pred.width / pred.height;
                const float det_aspect = static_cast<float>(det.width) / static_cast<float>(det.height);
                const float aspect_ratio =
                    std::max(pred_aspect, det_aspect) / std::max(std::min(pred_aspect, det_aspect), 0.01f);
                if (area_ratio > 2.5f || aspect_ratio > 2.0f)
                    return MatchMetric{};

                const float pred_cx = pred.x + pred.width * 0.5f;
                const float pred_cy = pred.y + pred.height * 0.5f;
                const float det_cx = static_cast<float>(det.x) + static_cast<float>(det.width) * 0.5f;
                const float det_cy = static_cast<float>(det.y) + static_cast<float>(det.height) * 0.5f;
                const float center_distance = std::hypot(pred_cx - det_cx, pred_cy - det_cy);
                const float pred_diag = std::hypot(pred.width, pred.height);
                const float det_diag = std::hypot(static_cast<float>(det.width), static_cast<float>(det.height));
                const float normalized_distance = center_distance / std::max((pred_diag + det_diag) * 0.5f, 1.0f);
                const float distance_limit = 1.0f + 0.25f * static_cast<float>(std::min(track.miss - 1, 2));
                if (normalized_distance > distance_limit)
                    return MatchMetric{};

                const float scale_penalty = std::min(std::fabs(std::log(area_ratio)) / std::log(2.5f), 1.0f);
                const float aspect_penalty = std::min(std::fabs(std::log(aspect_ratio)) / std::log(2.0f), 1.0f);
                const float combined_cost =
                    0.75f * (normalized_distance / distance_limit) + 0.15f * scale_penalty + 0.10f * aspect_penalty;
                return MatchMetric{true, combined_cost};
            },
            track_assignment, det_matched);

        // 更新已匹配轨迹
        for (size_t i = 0; i < track_count; ++i)
        {
            const int j = track_assignment[i];
            if (j < 0)
            {
                tracks[i].hits = 0;
                continue;
            }

            TrackEntry &tr = tracks[i];
            float *m = meas.ptr<float>();
            box_to_state(dets[j].box, m[0], m[1], m[2], m[3]);
            const cv::Mat est = tr.filter.correct(meas);
            tr.predicted_box =
                state_to_box(est.at<float>(0), est.at<float>(1), est.at<float>(2), est.at<float>(3));
            tr.miss = 0;
            ++tr.hits;
            ++tr.total_hits;
            if (!tr.confirmed && tr.hits >= tracker_min_hits)
                tr.confirmed = true;
            if (tr.confirmed)
                dets[j].track_id = tr.id;
        }

        // 未匹配检测创建新轨迹（跳过深度与空框）
        for (size_t j = 0; j < det_count; ++j)
        {
            if (det_matched[j] || dets[j].is_depth() || dets[j].box.width <= 0 || dets[j].box.height <= 0)
                continue;
            TrackEntry tr;
            tr.id = next_track_id++;
            tr.model_id = dets[j].model_id;
            tr.model_type = dets[j].model_type;
            tr.class_id = dets[j].class_id;
            tr.filter = make_kalman_filter(dets[j].box);
            tr.predicted_box = cv::Rect_<float>(static_cast<float>(dets[j].box.x), static_cast<float>(dets[j].box.y),
                                                static_cast<float>(dets[j].box.width),
                                                static_cast<float>(dets[j].box.height));
            tr.hits = 1;
            tr.total_hits = 1;
            tr.confirmed = (tracker_min_hits <= 1);
            if (tr.confirmed)
                dets[j].track_id = tr.id;
            tracks.push_back(std::move(tr));
        }

        prune();
    }

    void prune()
    {
        tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                                    [this](const TrackEntry &t) {
                                        return t.confirmed ? (t.miss > tracker_max_miss) : (t.miss > 0);
                                    }),
                     tracks.end());
    }
};

Tracker::Tracker(float tracker_iou_thresh, int tracker_max_miss, int tracker_min_hits)
    : impl_(std::make_unique<Impl>())
{
    impl_->tracker_iou_thresh = clamp01(tracker_iou_thresh);
    impl_->tracker_max_miss = std::max(1, tracker_max_miss);
    impl_->tracker_min_hits = std::max(1, tracker_min_hits);
}

Tracker::~Tracker() = default;
Tracker::Tracker(Tracker &&) noexcept = default;
Tracker &Tracker::operator=(Tracker &&) noexcept = default;

void Tracker::update(std::vector<AlgoResult> &detections)
{
    impl_->update(detections);
}

void Tracker::reset()
{
    impl_->tracks.clear();
    impl_->next_track_id = 1;
}

void Tracker::setTrackerIoUThresh(float thresh)
{
    impl_->tracker_iou_thresh = clamp01(thresh);
}

void Tracker::setTrackerMaxMiss(int max_miss)
{
    impl_->tracker_max_miss = std::max(1, max_miss);
}
