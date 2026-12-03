#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include <opencv2/opencv.hpp>

#include <channel.h>
#include <drawing.h>
#include <types.h>

namespace crane_safety
{

struct LatchUpdate
{
    bool active = false;
    bool triggered = false;
    bool cleared = false;
    uint64_t confirm_elapsed_ms = 0;
    uint64_t clear_elapsed_ms = 0;
};

/* 对抖动的逐帧布尔条件做“持续确认 + 延迟解除”。 */
class ViolationLatch
{
  public:
    LatchUpdate update(bool observed, uint64_t now_ms, uint64_t confirm_ms, uint64_t clear_ms)
    {
        LatchUpdate out;
        if (observed)
        {
            clear_since_ms_ = 0;
            if (!active_)
            {
                if (candidate_since_ms_ == 0)
                    candidate_since_ms_ = now_ms;
                if (confirm_ms == 0 || now_ms - candidate_since_ms_ >= confirm_ms)
                {
                    active_ = true;
                    candidate_since_ms_ = 0;
                    out.triggered = true;
                }
            }
        }
        else
        {
            candidate_since_ms_ = 0;
            if (active_)
            {
                if (clear_since_ms_ == 0)
                    clear_since_ms_ = now_ms;
                if (clear_ms == 0 || now_ms - clear_since_ms_ >= clear_ms)
                {
                    active_ = false;
                    clear_since_ms_ = 0;
                    out.cleared = true;
                }
            }
        }
        if (candidate_since_ms_ != 0 && now_ms >= candidate_since_ms_)
            out.confirm_elapsed_ms = now_ms - candidate_since_ms_;
        if (clear_since_ms_ != 0 && now_ms >= clear_since_ms_)
            out.clear_elapsed_ms = now_ms - clear_since_ms_;
        out.active = active_;
        return out;
    }

    void reset()
    {
        active_ = false;
        candidate_since_ms_ = 0;
        clear_since_ms_ = 0;
    }

    bool active() const
    {
        return active_;
    }

  private:
    bool active_ = false;
    uint64_t candidate_since_ms_ = 0;
    uint64_t clear_since_ms_ = 0;
};

static inline std::vector<std::string> split_labels(const std::string &csv)
{
    std::vector<std::string> labels;
    std::istringstream input(csv);
    std::string item;
    while (std::getline(input, item, ','))
    {
        const auto first =
            std::find_if_not(item.begin(), item.end(), [](unsigned char ch) { return std::isspace(ch) != 0; });
        const auto last =
            std::find_if_not(item.rbegin(), item.rend(), [](unsigned char ch) { return std::isspace(ch) != 0; }).base();
        if (first < last)
            labels.emplace_back(first, last);
    }
    return labels;
}

static inline bool result_matches(const AlgoResult &result, const std::vector<std::string> &labels, float min_score)
{
    // -ffast-math 会优化 std::isfinite，直接检查 IEEE-754 指数位。
    uint32_t score_bits = 0;
    static_assert(sizeof(score_bits) == sizeof(result.score), "32-bit score required");
    std::memcpy(&score_bits, &result.score, sizeof(score_bits));
    if ((score_bits & 0x7f800000U) == 0x7f800000U || result.score < min_score || result.score > 1.0f ||
        result.box.width <= 0 || result.box.height <= 0)
        return false;
    return !labels.empty() && std::find(labels.begin(), labels.end(), result.label) != labels.end();
}

static inline bool foot_point_in_polygon(const AlgoResult &result, const RoiZone *zone)
{
    if (!zone || zone->polygon.size() < 3)
        return false;
    const cv::Point foot(result.box.x + result.box.width / 2, result.box.y + result.box.height);
    return cv::pointPolygonTest(zone->polygon, foot, false) >= 0;
}

static inline uint64_t seconds_to_ms(float seconds)
{
    if (!(seconds > 0.0f))
        return 0;
    return static_cast<uint64_t>(std::llround(static_cast<double>(seconds) * 1000.0));
}

static inline const AlgoResult *select_hook_target(const std::vector<AlgoResult> *results, int class_id,
                                                   float min_score, int preferred_track_id,
                                                   bool require_positive_box = false)
{
    if (!results)
        return nullptr;
    const AlgoResult *same_track = nullptr;
    const AlgoResult *highest_score = nullptr;
    for (const AlgoResult &result : *results)
    {
        if (result.class_id != class_id || result.score < min_score)
            continue;
        if (require_positive_box && (result.box.width <= 0 || result.box.height <= 0))
            continue;
        if (preferred_track_id >= 0 && result.track_id == preferred_track_id)
            same_track = &result;
        if (!highest_score || result.score > highest_score->score)
            highest_score = &result;
    }
    return same_track ? same_track : highest_score;
}

static inline void draw_outlined_status(ChannelContext *ctx, const char *text, const cv::Point &pos,
                                        const cv::Scalar &foreground)
{
    draw_text(ctx, text, pos, foreground, 0.7, 1, DrawCommand::ALL,
              /*shadow_enabled=*/true, cv::Scalar(15, 45, 90), 2);
}

} // namespace crane_safety
