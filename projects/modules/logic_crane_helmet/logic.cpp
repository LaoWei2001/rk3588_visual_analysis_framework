#include <algorithm>
#include <channel.h>
#include <drawing.h>

#include <cstdio>
#include <memory>
#include <string>

#include "detection_utils.h"
#include "helmet_guard.h"

namespace
{

enum HelmetSetting
{
    PERSON_MIN_SCORE = 0,
    HELMET_MIN_SCORE,
    BARE_HEAD_MIN_SCORE,
    PERSON_MIN_WIDTH,
    PERSON_MIN_HEIGHT,
    HELMET_CONFIRM_TIME,
    HELMET_CLEAR_TIME,
    HELMET_SETTING_COUNT
};

struct HelmetLogicState
{
    crane_safety::HelmetGuard guard;
    bool controls_initialized = false;
    float person_min_score = 0.3f;
    float helmet_min_score = 0.3f;
    float bare_head_min_score = 0.3f;
    int person_min_width = 40;
    int person_min_height = 40;
    crane_safety::HelmetConfig configured;
    crane_safety::HelmetConfig::AlarmMode alarm_mode = crane_safety::HelmetConfig::MissingHelmet;
    uint64_t confirm_ms = 500;
    uint64_t clear_ms = 1000;
    HelmetSetting selected_setting = PERSON_MIN_SCORE;
    std::string cached_person_csv;
    std::string cached_helmet_csv;
    std::string cached_bare_head_csv;
    std::vector<std::string> cached_person_labels;
    std::vector<std::string> cached_helmet_labels;
    std::vector<std::string> cached_bare_head_labels;
};

using crane_safety::draw_outlined_status;

void initialize_controls(ChannelContext *ctx, HelmetLogicState &state)
{
    // 网页修改的参数立即生效；按钮覆盖值在该项配置未改变时继续保留。
    const float person = ctx->param_float("person_min_score");
    const float helmet = ctx->param_float("helmet_min_score");
    const float head = ctx->param_float("bare_head_min_score");
    const int width =
        static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(640, ctx->param_int("person_min_width"))));
    const int height =
        static_cast<int>(std::max<int64_t>(0, std::min<int64_t>(640, ctx->param_int("person_min_height"))));
    const uint64_t confirm = crane_safety::seconds_to_ms(ctx->param_float("confirm_sec"));
    const uint64_t clear = crane_safety::seconds_to_ms(ctx->param_float("clear_sec"));
    if (!state.controls_initialized || person != state.configured.person_min_score)
        state.person_min_score = person;
    if (!state.controls_initialized || helmet != state.configured.helmet_min_score)
        state.helmet_min_score = helmet;
    if (!state.controls_initialized || head != state.configured.bare_head_min_score)
        state.bare_head_min_score = head;
    if (!state.controls_initialized || width != state.configured.person_min_width)
        state.person_min_width = width;
    if (!state.controls_initialized || height != state.configured.person_min_height)
        state.person_min_height = height;
    if (!state.controls_initialized || confirm != state.configured.confirm_ms)
        state.confirm_ms = confirm;
    if (!state.controls_initialized || clear != state.configured.clear_ms)
        state.clear_ms = clear;
    state.configured.person_min_score = person;
    state.configured.helmet_min_score = helmet;
    state.configured.bare_head_min_score = head;
    state.configured.confirm_ms = confirm;
    state.configured.clear_ms = clear;
    state.configured.person_min_width = width;
    state.configured.person_min_height = height;
    state.alarm_mode = ctx->param_string("alarm_mode") == "bare_head" ? crane_safety::HelmetConfig::BareHead
                                                                      : crane_safety::HelmetConfig::MissingHelmet;
    state.controls_initialized = true;
}

const char *helmet_setting_name(HelmetSetting setting)
{
    switch (setting)
    {
    case PERSON_MIN_SCORE:
        return "人员最低置信度";
    case HELMET_MIN_SCORE:
        return "安全帽最低置信度";
    case BARE_HEAD_MIN_SCORE:
        return "未戴帽头部最低置信度";
    case PERSON_MIN_WIDTH:
        return "无帽匹配人员框最小宽度";
    case PERSON_MIN_HEIGHT:
        return "无帽匹配人员框最小高度";
    case HELMET_CONFIRM_TIME:
        return "违规确认时间";
    case HELMET_CLEAR_TIME:
        return "告警解除时间";
    case HELMET_SETTING_COUNT:
        break;
    }
    return "未知参数";
}

void format_selected_setting(const HelmetLogicState &state, char *text, size_t size)
{
    if (state.selected_setting == HELMET_CONFIRM_TIME)
        std::snprintf(text, size, "参数: %s = %.1fs", helmet_setting_name(state.selected_setting),
                      state.confirm_ms / 1000.0);
    else if (state.selected_setting == HELMET_CLEAR_TIME)
        std::snprintf(text, size, "参数: %s = %.1fs", helmet_setting_name(state.selected_setting),
                      state.clear_ms / 1000.0);
    else if (state.selected_setting == PERSON_MIN_WIDTH || state.selected_setting == PERSON_MIN_HEIGHT)
        std::snprintf(text, size, "参数: %s = %d 像素", helmet_setting_name(state.selected_setting),
                      state.selected_setting == PERSON_MIN_WIDTH ? state.person_min_width : state.person_min_height);
    else
    {
        float value = state.person_min_score;
        if (state.selected_setting == HELMET_MIN_SCORE)
            value = state.helmet_min_score;
        else if (state.selected_setting == BARE_HEAD_MIN_SCORE)
            value = state.bare_head_min_score;
        std::snprintf(text, size, "参数: %s = %.2f", helmet_setting_name(state.selected_setting), value);
    }
}

void adjust_selected_setting(HelmetLogicState &state, bool increase)
{
    const float direction = increase ? 1.0f : -1.0f;
    switch (state.selected_setting)
    {
    case PERSON_MIN_SCORE:
        state.person_min_score = std::max(0.0f, std::min(1.0f, state.person_min_score + direction * 0.05f));
        break;
    case HELMET_MIN_SCORE:
    case BARE_HEAD_MIN_SCORE: {
        float &score =
            state.selected_setting == BARE_HEAD_MIN_SCORE ? state.bare_head_min_score : state.helmet_min_score;
        score = std::max(0.0f, std::min(1.0f, score + direction * 0.05f));
        break;
    }
    case PERSON_MIN_WIDTH:
    case PERSON_MIN_HEIGHT: {
        int &dimension = state.selected_setting == PERSON_MIN_WIDTH ? state.person_min_width : state.person_min_height;
        dimension = std::max(0, std::min(640, dimension + (increase ? 1 : -1)));
        break;
    }
    case HELMET_CONFIRM_TIME:
        if (increase)
            state.confirm_ms = std::min<uint64_t>(30000U, state.confirm_ms + 300U);
        else
            state.confirm_ms = state.confirm_ms >= 300U ? state.confirm_ms - 300U : 0U;
        break;
    case HELMET_CLEAR_TIME:
        if (increase)
            state.clear_ms = std::min<uint64_t>(30000U, state.clear_ms + 300U);
        else
            state.clear_ms = state.clear_ms >= 300U ? state.clear_ms - 300U : 0U;
        break;
    case HELMET_SETTING_COUNT:
        break;
    }
}

crane_safety::HelmetConfig read_config(ChannelContext *ctx, HelmetLogicState &state)
{
    initialize_controls(ctx, state);
    const std::string person_csv = ctx->param_string("person_labels");
    const std::string helmet_csv = ctx->param_string("helmet_labels");
    const std::string bare_head_csv = ctx->param_string("bare_head_labels");
    if (person_csv != state.cached_person_csv || state.cached_person_labels.empty())
    {
        state.cached_person_csv = person_csv;
        state.cached_person_labels = crane_safety::split_labels(person_csv);
    }
    if (helmet_csv != state.cached_helmet_csv || state.cached_helmet_labels.empty())
    {
        state.cached_helmet_csv = helmet_csv;
        state.cached_helmet_labels = crane_safety::split_labels(helmet_csv);
    }
    if (bare_head_csv != state.cached_bare_head_csv || state.cached_bare_head_labels.empty())
    {
        state.cached_bare_head_csv = bare_head_csv;
        state.cached_bare_head_labels = crane_safety::split_labels(bare_head_csv);
    }

    crane_safety::HelmetConfig config;
    config.enabled = true;
    config.alarm_mode = state.alarm_mode;
    config.person_labels = state.cached_person_labels;
    config.helmet_labels = state.cached_helmet_labels;
    config.bare_head_labels = state.cached_bare_head_labels;
    config.person_min_score = state.person_min_score;
    config.helmet_min_score = state.helmet_min_score;
    config.bare_head_min_score = state.bare_head_min_score;
    config.person_min_width = state.person_min_width;
    config.person_min_height = state.person_min_height;
    config.confirm_ms = state.confirm_ms;
    config.clear_ms = state.clear_ms;
    return config;
}

} // namespace

static LogicActionResult logic_crane_helmet_action(ChannelContext *ctx, const LogicAction *action)
{
    if (!ctx || !ctx->state || !action)
        return {false, "ctx or action is null"};
    if (!*ctx->state)
        *ctx->state = std::make_shared<HelmetLogicState>();
    HelmetLogicState &state = *std::static_pointer_cast<HelmetLogicState>(*ctx->state);
    initialize_controls(ctx, state);
    if (action->name == "reset_helmet_alarm")
    {
        state.guard.reset();
        return {true, "安全帽违规确认和解除状态已复位"};
    }
    if (action->name == "switch_helmet_setting")
    {
        state.selected_setting = static_cast<HelmetSetting>((static_cast<int>(state.selected_setting) + 1) %
                                                            static_cast<int>(HELMET_SETTING_COUNT));
        return {true, std::string("当前参数：") + helmet_setting_name(state.selected_setting)};
    }
    if (action->name == "helmet_setting_decrease" || action->name == "helmet_setting_increase")
    {
        adjust_selected_setting(state, action->name == "helmet_setting_increase");
        char message[192];
        format_selected_setting(state, message, sizeof(message));
        return {true, message};
    }
    return {false, "unsupported action: " + action->name};
}

static void logic_crane_helmet(ChannelContext *ctx)
{
    if (!ctx || !ctx->state || !ctx->results)
        return;
    if (!*ctx->state)
        *ctx->state = std::make_shared<HelmetLogicState>();
    HelmetLogicState &state = *std::static_pointer_cast<HelmetLogicState>(*ctx->state);

    const std::string roi_name = ctx->param_string("roi_name");
    const RoiZone *zone = roi_name.empty() ? nullptr : ctx->roi_by_name(roi_name.c_str());
    if (!ctx->infer_enabled)
    {
        state.guard.reset();
        const bool roi_available = zone && zone->polygon.size() >= 3;
        ctx->publish_bool("helmet_roi_available", roi_available);
        ctx->publish_bool("helmet_alarm", false);
        ctx->publish_int("helmet_person_count", 0);
        ctx->publish_int("unhelmeted_count", 0);
        ctx->publish_int("helmet_unknown_count", 0);
        draw_outlined_status(ctx, "安全帽检测: 已关闭", cv::Point(18, 32), cv::Scalar(180, 180, 180));
        return;
    }
    const crane_safety::HelmetConfig config = read_config(ctx, state);
    const crane_safety::HelmetResult result = state.guard.update(*ctx->results, zone, ctx->timestamp_ms, config);

    ctx->publish_bool("helmet_roi_available", result.roi_available);
    ctx->publish_bool("helmet_alarm", result.alarm);
    ctx->publish_int("helmet_person_count", result.person_count);
    ctx->publish_int("unhelmeted_count", result.unhelmeted_count);
    ctx->publish_int("helmet_unknown_count", result.unknown_count);

    char line1[192];
    char line2[192];
    char line3[192];
    char line4[192];
    char line5[192];
    char mode_line[192];
    char head_line[192];
    char width_line[256];
    char height_line[256];
    if (!result.roi_available)
        std::snprintf(line1, sizeof(line1), "安全帽检测: 未找到ROI %s", roi_name.c_str());
    else
        std::snprintf(line1, sizeof(line1), "人员: %d  未戴: %d  待判断: %d  告警: %s", result.person_count,
                      result.unhelmeted_count, result.unknown_count, result.alarm ? "是" : "否");
    std::snprintf(mode_line, sizeof(mode_line), "判断方式: %s",
                  config.alarm_mode == crane_safety::HelmetConfig::BareHead ? "检测到未戴帽头部"
                                                                            : "裸头优先 + 人员宽高过滤");
    std::snprintf(line2, sizeof(line2), "人员置信度: %.2f", state.person_min_score);
    std::snprintf(line3, sizeof(line3), "安全帽置信度: %.2f", state.helmet_min_score);
    std::snprintf(head_line, sizeof(head_line), "裸头置信度: %.2f", state.bare_head_min_score);
    std::snprintf(width_line, sizeof(width_line), "宽度阈值: %dpx  当前最大宽: %dpx%s", state.person_min_width,
                  result.max_person_width,
                  config.alarm_mode == crane_safety::HelmetConfig::BareHead ? " (裸头模式不使用)" : "");
    std::snprintf(height_line, sizeof(height_line), "高度阈值: %dpx  当前最大高: %dpx  小框待判断: %d",
                  state.person_min_height, result.max_person_height, result.small_person_count);
    std::snprintf(line4, sizeof(line4), "违规确认: %.1f/%.1fs", result.confirm_elapsed_ms / 1000.0,
                  state.confirm_ms / 1000.0);
    std::snprintf(line5, sizeof(line5), "告警解除: %.1f/%.1fs", result.clear_elapsed_ms / 1000.0,
                  state.clear_ms / 1000.0);
    const cv::Scalar normal_color(240, 240, 240);
    const cv::Scalar selected_color(0, 255, 255);
    draw_outlined_status(ctx, line1, cv::Point(18, 32),
                         result.alarm ? cv::Scalar(0, 0, 255) : cv::Scalar(240, 240, 240));
    draw_outlined_status(ctx, mode_line, cv::Point(18, 62), normal_color);
    draw_outlined_status(ctx, line2, cv::Point(18, 92),
                         state.selected_setting == PERSON_MIN_SCORE ? selected_color : normal_color);
    draw_outlined_status(ctx, line3, cv::Point(18, 122),
                         state.selected_setting == HELMET_MIN_SCORE ? selected_color : normal_color);
    draw_outlined_status(ctx, head_line, cv::Point(18, 152),
                         state.selected_setting == BARE_HEAD_MIN_SCORE ? selected_color : normal_color);
    draw_outlined_status(ctx, width_line, cv::Point(18, 182),
                         state.selected_setting == PERSON_MIN_WIDTH ? selected_color : normal_color);
    draw_outlined_status(ctx, height_line, cv::Point(18, 212),
                         state.selected_setting == PERSON_MIN_HEIGHT ? selected_color : normal_color);
    draw_outlined_status(ctx, line4, cv::Point(18, 242),
                         state.selected_setting == HELMET_CONFIRM_TIME ? selected_color : normal_color);
    draw_outlined_status(ctx, line5, cv::Point(18, 272),
                         state.selected_setting == HELMET_CLEAR_TIME ? selected_color : normal_color);
}

REGISTER_LOGIC(logic_crane_helmet);
REGISTER_LOGIC_ACTION(logic_crane_helmet, logic_crane_helmet_action);
