/*
 * 安全穿戴编排（通道适配层）：读参数 → ROI 过滤 → ppe_guard::Guard 状态机 → 绘图 / 上报 / 发布。
 *
 * 判定逻辑全部在 ppe_guard.h/.cpp 里，不接触 ChannelContext，便于 engine/tests/ppe 回归。
 * 本文件只负责：参数解析、作业区域过滤、画框、事件提交与输出发布。
 */
#include <channel.h>
#include <drawing.h>
#include <events.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ppe_guard.h"
#include "machine/presence.h"

namespace
{

struct GuardState
{
    ppe_guard::Guard guard;
    machine_presence::State machine;
    int unmatched_frames = 0;    /* 有检测结果却没有一个人命中 person_labels 的连续帧数 */
    float score_override = 0.0f; /* 现场按钮调过的灵敏度；0 表示跟随配置 */
    bool debug_visible = false;    /* 画面左下角调试信息是否显示 */
    int zones_override = -1;       /* 区域线框按钮覆盖：-1 跟随配置，0 隐藏，1 显示 */
    bool zones_param_init = false; /* 记录上次配置值，热重载改参数时自动清除按钮覆盖 */
    bool last_zones_param = false;
    const void *cached_config_ptr = nullptr;
    std::string cached_params_json;
    bool config_cached = false;
    ppe_guard::Config cached_config;
};

const cv::Scalar neutral(238, 238, 238);
const cv::Scalar amber(64, 195, 255);
const cv::Scalar alarm_red(92, 100, 255);

void draw_status_line(ChannelContext *ctx, int row, const std::string &text, const cv::Scalar &color)
{
    draw_text(ctx, text.c_str(), {ctx->business_size().width - 114, 23 + 21 * row}, color, 0.43, 1,
              DrawCommand::ALL, true);
}

void draw_ppe_companion_card(ChannelContext *ctx, int top_y, const cv::Scalar &accent, const std::string &header,
                             const cv::Scalar &header_color, const std::string &summary,
                             const cv::Scalar &summary_color, const std::vector<std::string> &details = {})
{
    const int card_w = machine_presence::hud_width;
    const int card_x = std::max(8, ctx->business_size().width - card_w - machine_presence::hud_margin_right);
    const int card_y = top_y + 8;
    const int detail_rows = static_cast<int>(details.size());
    const int card_h = (summary.empty() ? 36 : 62) + (detail_rows > 0 ? 6 + 19 * detail_rows : 0);
    const bool is_alarm = (accent == machine_presence::red);

    draw_rect(ctx, {card_x, card_y, card_w, card_h}, machine_presence::hud_bg, -1, 0.76);
    draw_rect(ctx, {card_x, card_y, card_w, card_h}, is_alarm ? machine_presence::red : machine_presence::hud_border,
              1, is_alarm ? 0.95 : 0.65);
    draw_rect(ctx, {card_x, card_y, 3, card_h}, accent, -1, 0.95);

    draw_rect(ctx, {card_x + 11, card_y + 13, 5, 9}, accent, -1, 1.0);
    machine_presence::hud_text(ctx, header, {card_x + 21, card_y + 23}, header_color, 0.39, 1);

    if (!summary.empty())
        machine_presence::hud_text(ctx, summary, {card_x + 12, card_y + 49}, summary_color, 0.34, 1);

    for (int i = 0; i < detail_rows; ++i)
        machine_presence::hud_text(ctx, details[static_cast<size_t>(i)], {card_x + 12, card_y + 71 + 19 * i},
                                   machine_presence::red, 0.34, 1);
}

void publish_idle(ChannelContext *ctx)
{
    ctx->publish_bool("ppe_alarm", false);
    ctx->publish_int("confirmed_people", 0);
    ctx->publish_int("candidate_observations", 0);
    ctx->publish_int("rejected_observations", 0);
    ctx->publish_int("duplicate_observations", 0);
    ctx->publish_int("vetoed_observations", 0);
    ctx->publish_int("tracked_people", 0);
}

ppe_guard::Config load_config(ChannelContext *ctx)
{
    ppe_guard::Config config;
    const std::string glove_labels = ctx->param_string("no_gloves_labels");
    config.person_labels = ppe_guard::split_labels(ctx->param_string("person_labels"));
    config.violation_labels[ppe_guard::PART_HELMET] = ppe_guard::split_labels(ctx->param_string("no_helmet_labels"));
    config.violation_labels[ppe_guard::PART_WORKWEAR] =
        ppe_guard::split_labels(ctx->param_string("no_workwear_labels"));
    config.violation_labels[ppe_guard::PART_HAND_LEFT] = ppe_guard::split_labels(glove_labels);
    config.violation_labels[ppe_guard::PART_HAND_RIGHT] = ppe_guard::split_labels(glove_labels);

    const bool gloves_enabled = ctx->param_bool("check_gloves");
    config.enabled = {
        {ctx->param_bool("check_helmet"), ctx->param_bool("check_workwear"), gloves_enabled, gloves_enabled}};

    config.person_min_score = static_cast<float>(ctx->param_float("person_min_score"));
    config.violation_min_score = static_cast<float>(ctx->param_float("violation_min_score"));
    config.glove_min_score = static_cast<float>(ctx->param_float("glove_min_score"));
    config.keypoint_min_score = static_cast<float>(ctx->param_float("keypoint_min_score"));
    config.evidence_window_ms = static_cast<uint64_t>(ctx->param_int("evidence_window_sec")) * 1000U;
    config.evidence_gap_ms = static_cast<uint64_t>(ctx->param_int("evidence_gap_ms"));
    config.required_observations = static_cast<size_t>(ctx->param_int("required_observations"));
    config.required_span_ms = static_cast<uint64_t>(ctx->param_int("required_span_ms"));
    config.reacquire_gap_ms = static_cast<uint64_t>(ctx->param_int("reacquire_gap_ms"));
    config.state_ttl_ms = static_cast<uint64_t>(ctx->param_int("state_ttl_sec")) * 1000U;

    config.geometry_gate = ctx->param_bool("geometry_gate");
    config.helmet_top_ratio = static_cast<float>(ctx->param_float("helmet_top_ratio"));
    config.helmet_area_min_ratio = static_cast<float>(ctx->param_float("helmet_area_min_ratio"));
    config.helmet_area_max_ratio = static_cast<float>(ctx->param_float("helmet_area_max_ratio"));
    config.helmet_head_ratio = static_cast<float>(ctx->param_float("helmet_head_ratio"));
    config.helmet_search_up_ratio = static_cast<float>(ctx->param_float("helmet_search_up_ratio"));
    config.helmet_search_side_ratio = static_cast<float>(ctx->param_float("helmet_search_side_ratio"));
    config.workwear_top_ratio = static_cast<float>(ctx->param_float("workwear_top_ratio"));
    config.workwear_bottom_ratio = static_cast<float>(ctx->param_float("workwear_bottom_ratio"));
    config.glove_wrist_ratio = static_cast<float>(ctx->param_float("glove_wrist_ratio"));
    config.hand_attach_ratio = static_cast<float>(ctx->param_float("hand_attach_ratio"));
    config.dedupe_iou = static_cast<float>(ctx->param_float("dedupe_iou"));
    config.require_pose_for_violation = ctx->param_bool("require_pose_for_violation");
    config.positive_veto = ctx->param_bool("positive_veto");
    config.helmet_infer_by_absence = ctx->param_bool("helmet_infer_by_absence");
    config.workwear_require_positive = ctx->param_bool("workwear_require_positive");
    config.workwear_min_person_height = static_cast<float>(ctx->param_float("workwear_min_person_height"));
    config.absence_min_person_score = static_cast<float>(ctx->param_float("absence_min_person_score"));
    config.positive_min_score = static_cast<float>(ctx->param_float("positive_min_score"));
    config.glove_require_pose = ctx->param_bool("glove_require_pose");
    config.positive_labels[ppe_guard::PART_HELMET] =
        ppe_guard::split_labels(ctx->param_string("helmet_positive_labels"));
    config.positive_labels[ppe_guard::PART_WORKWEAR] =
        ppe_guard::split_labels(ctx->param_string("workwear_positive_labels"));
    const std::vector<std::string> glove_positive = ppe_guard::split_labels(ctx->param_string("glove_positive_labels"));
    config.positive_labels[ppe_guard::PART_HAND_LEFT] = glove_positive;
    config.positive_labels[ppe_guard::PART_HAND_RIGHT] = glove_positive;
    return config;
}

static void logic_ppe_guard(ChannelContext *ctx)
{
    if (!ctx || !ctx->state || !ctx->results)
        return;
    for (AlgoResult &result : *ctx->results)
        result.show_detection_box = false;
    if (!*ctx->state)
        *ctx->state = std::make_shared<GuardState>();
    GuardState &state = *std::static_pointer_cast<GuardState>(*ctx->state);

    const bool machine_enabled = ctx->param_bool("machine_enabled");
    const bool zones_param = ctx->param_bool("show_machine_zones");
    if (!state.zones_param_init)
    {
        state.zones_param_init = true;
        state.last_zones_param = zones_param;
    }
    else if (zones_param != state.last_zones_param)
    {
        state.last_zones_param = zones_param;
        state.zones_override = -1;
    }
    const bool show_machine_zones = state.zones_override >= 0 ? (state.zones_override != 0) : zones_param;
    const bool show_machine_foot_points = ctx->param_bool("show_machine_foot_points");
    const int machine_hud_bottom =
        machine_enabled ? machine_presence::update(ctx, state.machine, show_machine_zones, show_machine_foot_points)
                        : 0;

    if (!ctx->infer_enabled)
    {
        publish_idle(ctx);
        if (machine_enabled)
            draw_ppe_companion_card(ctx, machine_hud_bottom, machine_presence::amber, "穿戴监测 · 已暂停",
                                    machine_presence::amber, "", machine_presence::text_muted);
        else
            draw_status_line(ctx, 0, "检测已暂停", amber);
        return;
    }

    const std::string roi_name = ctx->param_string("roi_name");
    const int roi = roi_name.empty() ? ROI_FRAME : roi_find(ctx, roi_name.c_str());
    if (roi == ROI_NONE)
    {
        /* 区域名写错时不做“整帧兜底”，避免把全画面的人都算进作业区。 */
        publish_idle(ctx);
        if (machine_enabled)
            draw_ppe_companion_card(ctx, machine_hud_bottom, machine_presence::amber, "穿戴监测 · 区域未找到",
                                    machine_presence::amber, "", machine_presence::text_muted);
        else
            draw_status_line(ctx, 0, "作业区域未找到", amber);
        return;
    }

    if (!ctx->inference_valid)
    {
        publish_idle(ctx);
        if (machine_enabled)
            draw_ppe_companion_card(ctx, machine_hud_bottom, machine_presence::amber, "穿戴监测 · 等待推理",
                                    machine_presence::amber, "", machine_presence::text_muted);
        else
            draw_status_line(ctx, 0, "等待推理结果", amber);
        return;
    }

    if (!ctx->config || !state.config_cached || state.cached_config_ptr != ctx->config ||
        state.cached_params_json != ctx->config->logic_parameters_json)
    {
        state.cached_config = load_config(ctx);
        state.cached_config_ptr = ctx->config;
        state.cached_params_json = ctx->config ? ctx->config->logic_parameters_json : std::string();
        state.config_cached = ctx->config != nullptr;
    }
    ppe_guard::Config config = state.cached_config;
    if (state.score_override > 0.0f)
        config.violation_min_score = state.score_override;

    /* ROI 过滤只影响参与判定的人员及其姿态结果；其余检测结果原样保留。 */
    std::vector<AlgoResult> roi_results;
    const std::vector<AlgoResult> *results = ctx->results;
    if (roi != ROI_FRAME)
    {
        roi_results.reserve(ctx->results->size());
        for (const AlgoResult &result : *ctx->results)
        {
            const bool is_person = ppe_guard::matches_label(result.label, config.person_labels);
            if ((is_person || result.is_coco17_pose()) && !roi_contains(ctx, result.box, roi))
                continue;
            roi_results.push_back(result);
        }
        results = &roi_results;
    }

    const ppe_guard::Outcome outcome = state.guard.update(*results, ctx->timestamp_ms, config);

    int confirmed_people = 0;
    int helmet_people = 0;
    int workwear_people = 0;
    int glove_people = 0;
    bool has_localized_alarm = false;
    for (const ppe_guard::Evaluation &person : outcome.people)
    {
        for (const ppe_guard::AlarmRegion &region : person.regions)
        {
            const cv::Scalar color = region.inferred ? cv::Scalar(0, 165, 255) : cv::Scalar(0, 0, 255);
            std::string label = "#" + std::to_string(person.track_id) + " " + ppe_guard::part_full_name(region.part);
            if (region.inferred)
                label += "（推断）";
            draw_rect(ctx, region.box, color, 2);
            draw_text(ctx, label.c_str(), {region.box.x, std::max(15, region.box.y - 3)}, color,
                      0.45, 1, DrawCommand::ALL, true);
        }
        if (!person.violation)
            continue;
        ++confirmed_people;
        has_localized_alarm = has_localized_alarm || !person.regions.empty();
        if (person.status[ppe_guard::PART_HELMET] == ppe_guard::PART_VIOLATION)
            ++helmet_people;
        if (person.status[ppe_guard::PART_WORKWEAR] == ppe_guard::PART_VIOLATION)
            ++workwear_people;
        if (person.gloves_unsided || person.status[ppe_guard::PART_HAND_LEFT] == ppe_guard::PART_VIOLATION ||
            person.status[ppe_guard::PART_HAND_RIGHT] == ppe_guard::PART_VIOLATION)
            ++glove_people;
    }

    const bool ppe_disabled =
        std::none_of(config.enabled.begin(), config.enabled.end(), [](bool enabled) { return enabled; });
    if (machine_enabled)
    {
        const cv::Scalar accent = confirmed_people > 0           ? machine_presence::red
                                  : outcome.candidate_people > 0 ? machine_presence::amber
                                  : ppe_disabled                 ? machine_presence::amber
                                                                 : machine_presence::status_green;
        const std::string header = confirmed_people > 0
                                       ? (has_localized_alarm ? "穿戴报警 · 已确认违规" : "穿戴报警 · 部位待定位")
                                   : outcome.candidate_people > 0 ? "穿戴监测 · 疑似核验中"
                                   : ppe_disabled                 ? "穿戴监测 · 检查已关闭"
                                   : outcome.people.empty()       ? "穿戴监测 · 未检出人员"
                                                                  : "穿戴监测 · 正常";
        const cv::Scalar header_color = confirmed_people > 0           ? machine_presence::red
                                        : outcome.candidate_people > 0 ? machine_presence::amber
                                        : ppe_disabled                 ? machine_presence::amber
                                                                       : machine_presence::text_primary;
        const std::string summary =
            confirmed_people > 0
                ? ("全画面 " + std::to_string(outcome.people.size()) + " 人  |  违规 " +
                   std::to_string(confirmed_people) + " 人")
            : outcome.candidate_people > 0
                ? ("全画面 " + std::to_string(outcome.people.size()) + " 人  |  核验 " +
                   std::to_string(outcome.candidate_people) + " 人")
                : ("全画面 " + std::to_string(outcome.people.size()) + " 人  |  违规 0 人");
        const cv::Scalar summary_color = confirmed_people > 0           ? machine_presence::red
                                         : outcome.candidate_people > 0 ? machine_presence::amber
                                                                        : machine_presence::text_muted;
        std::vector<std::string> details;
        if (helmet_people > 0)
            details.push_back("未戴安全帽 " + std::to_string(helmet_people) + " 人");
        if (workwear_people > 0)
            details.push_back("工装异常 " + std::to_string(workwear_people) + " 人");
        if (glove_people > 0)
            details.push_back("未戴手套 " + std::to_string(glove_people) + " 人");
        draw_ppe_companion_card(ctx, machine_hud_bottom, accent, header, header_color, summary, summary_color, details);
    }
    else
    {
        if (confirmed_people > 0)
            draw_status_line(ctx, 0, has_localized_alarm ? "已确认违规" : "违规部位待定位", alarm_red);
        else if (outcome.candidate_people > 0)
            draw_status_line(ctx, 0, "疑似违规核验中", amber);
        else if (ppe_disabled)
            draw_status_line(ctx, 0, "穿戴检查已关闭", amber);
        else
            draw_status_line(ctx, 0, outcome.people.empty() ? "未检出人员" : "监测中 · 暂无报警", neutral);

        draw_status_line(ctx, 1, "当前人数 " + std::to_string(outcome.people.size()), neutral);
        draw_status_line(ctx, 2, "候选人数 " + std::to_string(outcome.candidate_people),
                         outcome.candidate_people > 0 ? amber : neutral);
        draw_status_line(ctx, 3, "报警人数 " + std::to_string(confirmed_people),
                         confirmed_people > 0 ? alarm_red : neutral);
        int row = 4;
        if (helmet_people > 0)
            draw_status_line(ctx, row++, "未戴安全帽 " + std::to_string(helmet_people) + "人", alarm_red);
        if (workwear_people > 0)
            draw_status_line(ctx, row++, "工装异常 " + std::to_string(workwear_people) + "人", alarm_red);
        if (glove_people > 0)
            draw_status_line(ctx, row, "未戴手套 " + std::to_string(glove_people) + "人", alarm_red);
    }

    // report_event snapshots this frame's drawing commands at submission.
    for (const ppe_guard::Evaluation &person : outcome.people)
    {
        if (!person.report_due)
            continue;
        std::string regions = "[";
        for (const ppe_guard::AlarmRegion &region : person.regions)
        {
            if (regions.size() > 1)
                regions += ",";
            char item[256];
            std::snprintf(item, sizeof(item),
                          R"({"part":"%s","source":"%s","x":%d,"y":%d,"w":%d,"h":%d})",
                          ppe_guard::part_full_name(region.part), region.inferred ? "inferred" : "detected",
                          region.box.x, region.box.y, region.box.width, region.box.height);
            regions += item;
        }
        regions += "]";
        EventRequest request;
        request.event_type = "logic_ppe_violation";
        request.message = "人员安全穿戴违规: " + person.violation_types;
        request.fields = {event_field("track_id", person.track_id),
                          event_field("violation_types", person.violation_types),
                          event_field("part_states", person.part_states), event_field("person_score", person.score),
                          event_field("frame_id", ctx->frame_id), event_field("video_time_ms", ctx->video_time_ms),
                          event_field("frame_width", ctx->business_size().width),
                          event_field("frame_height", ctx->business_size().height), event_json_field("regions", regions)};
        if (report_event(ctx, request).accepted())
            state.guard.mark_reported(person.track_id);
    }

    /* 左上角汇总：两行小字，避免大字号压住画面里的检测框标签。 */
    const cv::Scalar summary_color = confirmed_people > 0 ? cv::Scalar(0, 0, 255) : cv::Scalar(240, 240, 240);
    char summary[192];
    std::snprintf(summary, sizeof(summary), "PPE 候选%d 确认%d 人员%d", outcome.candidate_observations,
                  confirmed_people, static_cast<int>(outcome.people.size()));
    if (!state.debug_visible)
    {
        ctx->publish_bool("ppe_alarm", confirmed_people > 0);
        ctx->publish_int("confirmed_people", confirmed_people);
        ctx->publish_int("candidate_observations", outcome.candidate_observations);
        ctx->publish_int("rejected_observations", outcome.rejected_observations);
        ctx->publish_int("duplicate_observations", outcome.duplicate_observations);
        ctx->publish_int("vetoed_observations", outcome.vetoed_observations);
        ctx->publish_int("tracked_people", static_cast<int64_t>(outcome.people.size()));
        return;
    }
    const int debug_y = machine_enabled ? 520 : 24;
    draw_text(ctx, summary, cv::Point(12, debug_y), summary_color, 0.45, 1, DrawCommand::ALL, true);

    char counters[192];
    std::snprintf(counters, sizeof(counters), "丢弃%d 去重%d 否决%d", outcome.rejected_observations,
                  outcome.duplicate_observations, outcome.vetoed_observations);
    draw_text(ctx, counters, cv::Point(12, debug_y + 20), summary_color, 0.45, 1, DrawCommand::ALL, true);

    char tuning[192];
    std::snprintf(tuning, sizeof(tuning), "灵敏度%.2f", static_cast<double>(config.violation_min_score));
    draw_text(ctx, tuning, cv::Point(12, debug_y + 40), cv::Scalar(180, 220, 255), 0.4, 1, DrawCommand::ALL, true);

    /* 类别名自检：模型换了 label_path 没换时，这里能一眼看出对不上。 */
    if (!outcome.people.empty())
        state.unmatched_frames = 0;
    else if (!results->empty())
        ++state.unmatched_frames;
    if (state.unmatched_frames > 25)
        draw_text(ctx, "有检测框但没有人员类别: 检查 person_labels 与模型 label_path", cv::Point(12, debug_y + 60),
                  cv::Scalar(0, 0, 255), 0.45, 1, DrawCommand::ALL, true);

    /* 本帧实际出现的类别名与数量：判断类名是否和权重对得上。 */
    {
        std::vector<std::pair<std::string, int>> counts;
        for (const AlgoResult &result : *ctx->results)
        {
            bool found = false;
            for (size_t i = 0; i < counts.size(); ++i)
                if (counts[i].first == result.label)
                {
                    ++counts[i].second;
                    found = true;
                    break;
                }
            if (!found)
                counts.push_back(std::make_pair(result.label, 1));
        }
        std::stable_sort(counts.begin(), counts.end(),
                         [](const std::pair<std::string, int> &lhs, const std::pair<std::string, int> &rhs) {
                             return lhs.second > rhs.second;
                         });
        std::string tally = "标签:";
        char item[96];
        for (size_t i = 0; i < counts.size() && i < 4; ++i)
        {
            std::snprintf(item, sizeof(item), " %s%d", counts[i].first.c_str(), counts[i].second);
            tally += item;
        }
        const cv::Mat *frame = ctx->business_frame();
        const int tally_y = (frame != nullptr && !frame->empty()) ? frame->rows - 10 : 620;
        draw_text(ctx, tally.c_str(), cv::Point(12, tally_y), cv::Scalar(200, 255, 200), 0.4, 1, DrawCommand::ALL,
                  true);
    }

    ctx->publish_bool("ppe_alarm", confirmed_people > 0);
    ctx->publish_int("confirmed_people", confirmed_people);
    ctx->publish_int("candidate_observations", outcome.candidate_observations);
    ctx->publish_int("rejected_observations", outcome.rejected_observations);
    ctx->publish_int("duplicate_observations", outcome.duplicate_observations);
    ctx->publish_int("vetoed_observations", outcome.vetoed_observations);
    ctx->publish_int("tracked_people", static_cast<int64_t>(outcome.people.size()));
}

static LogicActionResult logic_ppe_guard_action(ChannelContext *ctx, const LogicAction *action)
{
    if (!ctx || !ctx->state || !action)
        return {false, "ctx or action is null"};
    if (!*ctx->state)
        *ctx->state = std::make_shared<GuardState>();
    GuardState &state = *std::static_pointer_cast<GuardState>(*ctx->state);

    if (action->name == "ppe_reset_alarm")
    {
        state.guard.reset();
        return {true, "已清除全部人员的确认状态与证据"};
    }
    if (action->name == "ppe_toggle_debug")
    {
        state.debug_visible = !state.debug_visible;
        return {true, state.debug_visible ? "调试信息已显示" : "调试信息已隐藏"};
    }
    if (action->name == "machine_toggle_zones")
    {
        const bool current =
            state.zones_override >= 0 ? (state.zones_override != 0) : ctx->param_bool("show_machine_zones");
        state.zones_override = current ? 0 : 1;
        return {true, state.zones_override ? "机台区域线框已显示" : "机台区域线框已隐藏"};
    }
    if (action->name == "ppe_sensitivity_up" || action->name == "ppe_sensitivity_down")
    {
        if (state.score_override <= 0.0f)
            state.score_override = ctx->param_float("violation_min_score");
        state.score_override += (action->name == "ppe_sensitivity_up") ? 0.05f : -0.05f;
        if (state.score_override > 0.95f)
            state.score_override = 0.95f;
        if (state.score_override < 0.50f)
            state.score_override = 0.50f;
        char message[96];
        std::snprintf(message, sizeof(message), "报警置信度门槛 %.2f", static_cast<double>(state.score_override));
        return {true, message};
    }
    return {false, "unsupported action: " + action->name};
}

} // namespace

REGISTER_LOGIC(logic_ppe_guard);
REGISTER_LOGIC_ACTION(logic_ppe_guard, logic_ppe_guard_action);
