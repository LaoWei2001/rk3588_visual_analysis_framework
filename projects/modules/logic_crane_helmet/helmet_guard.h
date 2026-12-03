#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "violation_latch.h"
#include <channel.h>
#include <types.h>

namespace crane_safety
{

struct HelmetConfig
{
    enum AlarmMode
    {
        MissingHelmet,
        BareHead
    } alarm_mode = MissingHelmet;
    bool enabled = false;
    std::vector<std::string> person_labels;
    std::vector<std::string> helmet_labels;
    std::vector<std::string> bare_head_labels;
    float person_min_score = 0.3f;
    float helmet_min_score = 0.3f;
    float bare_head_min_score = 0.3f;
    // 固定640×640业务画布的水平宽度和垂直高度；仅过滤缺少帽子/裸头证据的分支。
    int person_min_width = 40;
    int person_min_height = 40;
    uint64_t confirm_ms = 500;
    uint64_t clear_ms = 1000;
};

struct HelmetResult
{
    bool roi_available = false;
    bool alarm = false;
    bool triggered = false;
    bool cleared = false;
    int person_count = 0;
    int unhelmeted_count = 0;
    int unknown_count = 0;
    int small_person_count = 0;
    int max_person_width = 0;
    int max_person_height = 0;
    uint64_t confirm_elapsed_ms = 0;
    uint64_t clear_elapsed_ms = 0;
    std::vector<int> unhelmeted_track_ids;
};

class HelmetGuard
{
  public:
    HelmetResult update(std::vector<AlgoResult> &results, const RoiZone *zone, uint64_t now_ms,
                        const HelmetConfig &config);
    void reset();

  private:
    ViolationLatch latch_;
    HelmetConfig::AlarmMode mode_ = HelmetConfig::MissingHelmet;
    int person_min_width_ = 40;
    int person_min_height_ = 40;
    std::vector<AlgoResult *> persons_;
    std::vector<AlgoResult *> helmets_;
    std::vector<AlgoResult *> bare_heads_;
    std::vector<unsigned char> helmeted_;
    std::vector<unsigned char> unhelmeted_;
    std::vector<std::vector<int>> person_grid_;
};

} // namespace crane_safety
