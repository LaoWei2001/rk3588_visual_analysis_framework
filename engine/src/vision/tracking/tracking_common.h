#pragma once

#include <algorithm>
#include <cmath>
#include <opencv2/video/tracking.hpp>
#include <string>
#include <types.h>
#include <vector>

namespace vision
{
namespace tracking
{

inline float clamp01(float value)
{
    return std::isfinite(value) ? std::max(0.0f, std::min(value, 1.0f)) : 0.0f;
}

inline float rect_iou(const cv::Rect_<float> &a, const cv::Rect &b)
{
    if (a.width <= 0.0f || a.height <= 0.0f || b.width <= 0 || b.height <= 0)
        return 0.0f;
    const float left = std::max(a.x, static_cast<float>(b.x));
    const float top = std::max(a.y, static_cast<float>(b.y));
    const float right = std::min(a.x + a.width, static_cast<float>(b.x + b.width));
    const float bottom = std::min(a.y + a.height, static_cast<float>(b.y + b.height));
    const float intersection = std::max(0.0f, right - left) * std::max(0.0f, bottom - top);
    const float union_area = a.width * a.height + static_cast<float>(b.width * b.height) - intersection;
    return union_area > 0.0f ? intersection / union_area : 0.0f;
}

/* 状态向量: [cx, cy, area, aspect_ratio, vcx, vcy, varea] */
inline void box_to_state(const cv::Rect &box, float &cx, float &cy, float &area, float &ratio)
{
    const float width = static_cast<float>(box.width);
    const float height = static_cast<float>(box.height);
    cx = static_cast<float>(box.x) + width * 0.5f;
    cy = static_cast<float>(box.y) + height * 0.5f;
    area = width * height;
    ratio = height > 0.0f ? width / height : 1.0f;
}

inline cv::Rect_<float> state_to_box(float cx, float cy, float area, float ratio)
{
    area = std::max(area, 1.0f);
    ratio = std::max(ratio, 0.01f);
    const float width = std::sqrt(area * ratio);
    const float height = area / width;
    return cv::Rect_<float>(cx - width * 0.5f, cy - height * 0.5f, width, height);
}

inline cv::KalmanFilter make_kalman_filter(const cv::Rect &box)
{
    cv::KalmanFilter filter(7, 4, 0, CV_32F);
    filter.transitionMatrix = cv::Mat::eye(7, 7, CV_32F);
    filter.transitionMatrix.at<float>(0, 4) = 1.0f;
    filter.transitionMatrix.at<float>(1, 5) = 1.0f;
    filter.transitionMatrix.at<float>(2, 6) = 1.0f;

    filter.measurementMatrix = cv::Mat::zeros(4, 7, CV_32F);
    for (int i = 0; i < 4; ++i)
        filter.measurementMatrix.at<float>(i, i) = 1.0f;

    cv::setIdentity(filter.processNoiseCov);
    filter.processNoiseCov.at<float>(4, 4) = 0.01f;
    filter.processNoiseCov.at<float>(5, 5) = 0.01f;
    filter.processNoiseCov.at<float>(6, 6) = 0.0001f;

    cv::setIdentity(filter.measurementNoiseCov);
    filter.measurementNoiseCov.at<float>(0, 0) = 0.1f;
    filter.measurementNoiseCov.at<float>(1, 1) = 0.1f;
    filter.measurementNoiseCov.at<float>(2, 2) = 10.0f;
    filter.measurementNoiseCov.at<float>(3, 3) = 10.0f;

    cv::setIdentity(filter.errorCovPost, cv::Scalar::all(10.0f));
    filter.errorCovPost.at<float>(4, 4) = 10000.0f;
    filter.errorCovPost.at<float>(5, 5) = 10000.0f;
    filter.errorCovPost.at<float>(6, 6) = 10000.0f;

    float cx = 0.0f, cy = 0.0f, area = 1.0f, ratio = 1.0f;
    box_to_state(box, cx, cy, area, ratio);
    filter.statePost = cv::Mat::zeros(7, 1, CV_32F);
    filter.statePost.at<float>(0) = cx;
    filter.statePost.at<float>(1) = cy;
    filter.statePost.at<float>(2) = area;
    filter.statePost.at<float>(3) = ratio;
    return filter;
}

struct TrackEntry
{
    int id = -1;
    std::string model_id;
    std::string model_type;
    int class_id = -1;
    cv::KalmanFilter filter;
    cv::Rect_<float> predicted_box;
    int miss = 0;
    int hits = 0;
    int total_hits = 0;
    bool confirmed = false;
};

inline bool same_target_identity(const TrackEntry &track, const AlgoResult &det)
{
    return !det.is_depth() && det.box.width > 0 && det.box.height > 0 && track.model_id == det.model_id &&
           track.model_type == det.model_type && track.class_id == det.class_id;
}

inline void predict_tracks(std::vector<TrackEntry> &tracks)
{
    for (auto &track : tracks)
    {
        const cv::Mat state = track.filter.predict();
        track.predicted_box =
            state_to_box(state.at<float>(0), state.at<float>(1), state.at<float>(2), state.at<float>(3));
        ++track.miss;
    }
}

struct MatchMetric
{
    bool valid = false;
    float cost = 1.0f; // [0, 1]，越小越优
};

struct HungarianWorkspace
{
    std::vector<float> cost;
    std::vector<float> square;
    std::vector<float> u;
    std::vector<float> v;
    std::vector<float> minv;
    std::vector<int> p;
    std::vector<int> way;
    std::vector<unsigned char> used;
    std::vector<int> local_assignment;

    // 扁平矩阵 O(n^3) Kuhn-Munkres 最小代价分配；复用跨帧缓冲区避免重复堆分配。
    void solve(size_t rows, size_t cols)
    {
        if (rows == 0)
        {
            local_assignment.clear();
            return;
        }
        if (cols == 0)
        {
            local_assignment.assign(rows, -1);
            return;
        }

        const size_t n = std::max(rows, cols);
        const size_t stride = n + 1;
        const float big = 1e9f;

        square.assign(stride * stride, 0.0f);
        for (size_t i = 0; i < rows; ++i)
        {
            const float *src = cost.data() + i * cols;
            float *dst = square.data() + (i + 1) * stride + 1;
            std::copy(src, src + cols, dst);
        }

        u.assign(stride, 0.0f);
        v.assign(stride, 0.0f);
        p.assign(stride, 0);
        way.assign(stride, 0);

        for (size_t i = 1; i <= n; ++i)
        {
            p[0] = static_cast<int>(i);
            size_t j0 = 0;
            minv.assign(stride, big);
            used.assign(stride, 0);
            do
            {
                used[j0] = 1;
                const int i0 = p[j0];
                const float *row_cost = square.data() + static_cast<size_t>(i0) * stride;
                const float u_i0 = u[static_cast<size_t>(i0)];
                float delta = big;
                size_t j1 = 0;
                for (size_t j = 1; j <= n; ++j)
                {
                    if (used[j])
                        continue;
                    const float cur = row_cost[j] - u_i0 - v[j];
                    if (cur < minv[j])
                    {
                        minv[j] = cur;
                        way[j] = static_cast<int>(j0);
                    }
                    if (minv[j] < delta)
                    {
                        delta = minv[j];
                        j1 = j;
                    }
                }
                for (size_t j = 0; j <= n; ++j)
                {
                    if (used[j])
                    {
                        u[static_cast<size_t>(p[j])] += delta;
                        v[j] -= delta;
                    }
                    else
                    {
                        minv[j] -= delta;
                    }
                }
                j0 = j1;
            } while (p[j0] != 0);

            do
            {
                const int j1 = way[j0];
                p[j0] = p[static_cast<size_t>(j1)];
                j0 = static_cast<size_t>(j1);
            } while (j0 != 0);
        }

        local_assignment.assign(rows, -1);
        for (size_t j = 1; j <= n; ++j)
            if (p[j] > 0 && static_cast<size_t>(p[j]) <= rows && j <= cols)
                local_assignment[static_cast<size_t>(p[j]) - 1] = static_cast<int>(j) - 1;
    }
};

// 带门控的最大基数、最小代价分配：有效边代价落于 [-1, -1 + 1/(min(R,C)+1)]，无效边为 0。
template <typename MetricFn, typename MatchedVec>
inline void gated_assign(HungarianWorkspace &ws, const std::vector<size_t> &track_indices,
                         const std::vector<size_t> &det_indices, MetricFn metric_fn,
                         std::vector<int> &track_assignment, MatchedVec &det_matched)
{
    if (track_indices.empty() || det_indices.empty())
        return;

    const size_t rows = track_indices.size();
    const size_t cols = det_indices.size();
    const float tie_scale = 1.0f / static_cast<float>(std::min(rows, cols) + 1U);
    ws.cost.assign(rows * cols, 0.0f);

    for (size_t row = 0; row < rows; ++row)
    {
        for (size_t col = 0; col < cols; ++col)
        {
            const MatchMetric metric = metric_fn(track_indices[row], det_indices[col]);
            if (metric.valid)
                ws.cost[row * cols + col] = -1.0f + tie_scale * clamp01(metric.cost);
        }
    }

    ws.solve(rows, cols);
    for (size_t row = 0; row < rows; ++row)
    {
        const int col = ws.local_assignment[row];
        if (col < 0 || static_cast<size_t>(col) >= cols || ws.cost[row * cols + static_cast<size_t>(col)] >= 0.0f)
            continue;
        const size_t track_idx = track_indices[row];
        const size_t det_idx = det_indices[static_cast<size_t>(col)];
        track_assignment[track_idx] = static_cast<int>(det_idx);
        det_matched[det_idx] = 1;
    }
}

} // namespace tracking
} // namespace vision
