/**
 * @file bytetrack.cpp
 * @brief ByteTrack 的纯 C++/OpenCV 实现
 */
#include "tracking_common.h"
#include <bytetrack.h>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace vision::tracking;

struct ByteTracker::Impl
{
    float high_iou_thresh = 0.3f;
    float low_iou_thresh = 0.2f;
    float low_score_thresh = 0.1f;
    float default_high_score_thresh = 0.3f;
    int max_miss = 30;
    int min_hits = 3;
    int next_track_id = 1;
    std::unordered_map<std::string, float> model_high_thresholds;
    std::vector<TrackEntry> tracks;
    HungarianWorkspace workspace;
    std::vector<int> track_assignment;
    std::vector<unsigned char> detection_matched;
    std::vector<unsigned char> keep_detection;
    std::vector<size_t> high_detections;
    std::vector<size_t> low_detections;
    std::vector<size_t> confirmed_tracks;
    std::vector<size_t> tentative_tracks;
    std::vector<size_t> active_unmatched_tracks;
    std::vector<size_t> remaining_high;
    std::vector<AlgoResult> visible_scratch;
    cv::Mat measurement = cv::Mat::zeros(4, 1, CV_32F);

    float high_score_threshold(const AlgoResult &detection) const
    {
        const auto it = model_high_thresholds.find(detection.model_id);
        return it == model_high_thresholds.end() ? default_high_score_thresh : it->second;
    }

    void associate(const std::vector<size_t> &track_indices, const std::vector<size_t> &detection_indices,
                   const std::vector<AlgoResult> &detections, float iou_threshold)
    {
        gated_assign(
            workspace, track_indices, detection_indices,
            [this, &detections, iou_threshold](size_t track_index, size_t detection_index) {
                if (!same_target_identity(tracks[track_index], detections[detection_index]))
                    return MatchMetric{};
                const float iou = rect_iou(tracks[track_index].predicted_box, detections[detection_index].box);
                return MatchMetric{iou >= iou_threshold, 1.0f - iou};
            },
            track_assignment, detection_matched);
    }

    void correct_track(size_t track_index, AlgoResult &detection, bool allow_confirmation)
    {
        TrackEntry &track = tracks[track_index];
        float *m = measurement.ptr<float>();
        box_to_state(detection.box, m[0], m[1], m[2], m[3]);
        const cv::Mat estimate = track.filter.correct(measurement);
        track.predicted_box =
            state_to_box(estimate.at<float>(0), estimate.at<float>(1), estimate.at<float>(2), estimate.at<float>(3));
        track.miss = 0;
        ++track.hits;
        ++track.total_hits;
        if (allow_confirmation && !track.confirmed && track.hits >= min_hits)
        {
            track.confirmed = true;
            track.id = next_track_id++;
        }
        if (track.confirmed)
            detection.track_id = track.id;
    }

    void create_track(AlgoResult &detection)
    {
        TrackEntry track;
        track.model_id = detection.model_id;
        track.model_type = detection.model_type;
        track.class_id = detection.class_id;
        track.filter = make_kalman_filter(detection.box);
        track.predicted_box =
            cv::Rect_<float>(static_cast<float>(detection.box.x), static_cast<float>(detection.box.y),
                             static_cast<float>(detection.box.width), static_cast<float>(detection.box.height));
        track.hits = 1;
        track.total_hits = 1;
        track.confirmed = min_hits <= 1;
        if (track.confirmed)
        {
            track.id = next_track_id++;
            detection.track_id = track.id;
        }
        tracks.push_back(std::move(track));
    }

    void prune()
    {
        tracks.erase(std::remove_if(tracks.begin(), tracks.end(),
                                    [this](const TrackEntry &track) {
                                        return track.confirmed ? track.miss > max_miss : track.miss > 0;
                                    }),
                     tracks.end());
    }

    void update(std::vector<AlgoResult> &detections)
    {
        for (auto &detection : detections)
            detection.track_id = -1;

        predict_tracks(tracks);
        const size_t track_count = tracks.size();
        const size_t detection_count = detections.size();
        track_assignment.assign(track_count, -1);
        detection_matched.assign(detection_count, 0);
        keep_detection.assign(detection_count, 0);
        high_detections.clear();
        low_detections.clear();

        for (size_t i = 0; i < detection_count; ++i)
        {
            const AlgoResult &detection = detections[i];
            if (detection.is_depth())
            {
                keep_detection[i] = 1; // 深度图不参与跟踪，但必须原样保留给业务
                continue;
            }
            if (!std::isfinite(detection.score) || detection.box.width <= 0 || detection.box.height <= 0)
                continue;
            if (detection.score >= high_score_threshold(detection))
            {
                high_detections.push_back(i);
                keep_detection[i] = 1;
            }
            else if (detection.score >= low_score_thresh)
            {
                low_detections.push_back(i);
            }
        }

        confirmed_tracks.clear();
        tentative_tracks.clear();
        for (size_t i = 0; i < track_count; ++i)
            (tracks[i].confirmed ? confirmed_tracks : tentative_tracks).push_back(i);

        // 第一轮：高置信度框关联（含可重激活的已确认轨迹）
        associate(confirmed_tracks, high_detections, detections, high_iou_thresh);

        // 第二轮：低分框仅续接上一帧仍活跃的已确认轨迹
        active_unmatched_tracks.clear();
        for (size_t index : confirmed_tracks)
            if (track_assignment[index] < 0 && tracks[index].miss == 1)
                active_unmatched_tracks.push_back(index);
        associate(active_unmatched_tracks, low_detections, detections, low_iou_thresh);

        // 第三轮：暂定轨迹只能由高置信度框连续确认
        remaining_high.clear();
        for (size_t index : high_detections)
            if (!detection_matched[index])
                remaining_high.push_back(index);
        associate(tentative_tracks, remaining_high, detections, high_iou_thresh);

        for (size_t track_index = 0; track_index < track_count; ++track_index)
        {
            const int detection_index = track_assignment[track_index];
            if (detection_index < 0)
            {
                tracks[track_index].hits = 0;
                continue;
            }
            const bool high_match = keep_detection[static_cast<size_t>(detection_index)] != 0;
            correct_track(track_index, detections[static_cast<size_t>(detection_index)], high_match);
        }

        for (size_t detection_index : high_detections)
            if (!detection_matched[detection_index])
                create_track(detections[detection_index]);

        prune();

        visible_scratch.clear();
        visible_scratch.reserve(detections.size());
        for (size_t i = 0; i < detections.size(); ++i)
            if (keep_detection[i])
                visible_scratch.push_back(std::move(detections[i]));
        detections.swap(visible_scratch);
        visible_scratch.clear();
    }
};

ByteTracker::ByteTracker(float high_iou_thresh, float low_iou_thresh, float low_score_thresh, int tracker_max_miss,
                         int tracker_min_hits, float default_high_score_thresh)
    : impl_(std::make_unique<Impl>())
{
    impl_->high_iou_thresh = clamp01(high_iou_thresh);
    impl_->low_iou_thresh = clamp01(low_iou_thresh);
    impl_->low_score_thresh = clamp01(low_score_thresh);
    impl_->max_miss = std::max(1, tracker_max_miss);
    impl_->min_hits = std::max(1, tracker_min_hits);
    impl_->default_high_score_thresh = clamp01(default_high_score_thresh);
}

ByteTracker::~ByteTracker() = default;
ByteTracker::ByteTracker(ByteTracker &&) noexcept = default;
ByteTracker &ByteTracker::operator=(ByteTracker &&) noexcept = default;

void ByteTracker::update(std::vector<AlgoResult> &detections)
{
    impl_->update(detections);
}

void ByteTracker::setModelHighThresholds(const std::unordered_map<std::string, float> &thresholds)
{
    impl_->model_high_thresholds.clear();
    for (const auto &item : thresholds)
        impl_->model_high_thresholds[item.first] = clamp01(item.second);
}

void ByteTracker::reset()
{
    impl_->tracks.clear();
    impl_->next_track_id = 1;
}
