#pragma once
#include "../ppe_guard.h"
// 850T platform occupancy. Geometry and all track decisions use the SDK business canvas.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <channel.h>
#include <drawing.h>
#include <events.h>
#include <map>
#include <opencv2/imgproc.hpp>
#include <set>
#include <string>
#include <vector>

namespace machine_presence
{
using Point = cv::Point;
using Polygon = std::vector<Point>;

struct Visit
{
    int id = 0; // Stable visit number; a tracker ID can change after occlusion.
    int track = -1;
    Point last;
    uint64_t seen = 0;
    bool approaching = false;
    bool hidden = false;
    bool reported = false;
    std::string evidence;
    uint64_t last_near_door = 0;
    bool missing_at_door = false;
    uint64_t next_evidence = 0;
    uint64_t next_alarm = 0;
};

struct Step
{
    Point point;
    bool inside;
    uint64_t time;
};

struct State
{
    std::map<int, Visit> visits;
    std::map<int, Step> steps;
    int next_id = 1;
    uint64_t previous = 0;
    uint64_t initial_time = 0;
    bool started = false;
    std::map<int, uint64_t> initial_candidates;
    Polygon platform, blind;
    std::string cached_platform_text, cached_blind_text, cached_person_csv;
    cv::Size cached_poly_canvas;
    Polygon cached_param_platform, cached_param_blind;
    std::vector<std::string> cached_person_labels;
};

const cv::Scalar green(110, 215, 95), cyan(235, 205, 50), amber(30, 175, 245), red(68, 68, 239);
const cv::Scalar status_green(94, 197, 34);
const cv::Scalar hud_bg(26, 22, 18), hud_border(88, 78, 68), hud_divider(76, 68, 60);
const cv::Scalar text_primary(248, 245, 242), text_secondary(224, 220, 216), text_muted(186, 180, 172);
const cv::Scalar bar_track(68, 60, 52);

const int hud_width = 166;
const int hud_margin_right = 10;
const int hud_top = 14;

inline void hud_text(ChannelContext *ctx, const std::string &s, Point p, const cv::Scalar &color,
                     double scale = 0.36, int thickness = 1)
{
    draw_text(ctx, s.c_str(), p, color, scale, thickness, DrawCommand::ALL, true, cv::Scalar(0, 0, 0), 1);
}

inline bool crosses_gate(Point a, Point b, Point g, Point h)
{
    const auto cross = [](Point a, Point b, Point p) { return (b - a).cross(p - a); };
    return cross(g, h, a) * cross(g, h, b) < 0 && cross(a, b, g) * cross(a, b, h) <= 0;
}

inline Visit *tracked(State &s, int track)
{
    for (auto &entry : s.visits)
        if (entry.second.track == track)
            return &entry.second;
    return nullptr;
}

inline void clear_episode(Visit &v)
{
    v.hidden = v.approaching = v.reported = false;
    v.missing_at_door = false;
    v.evidence.clear();
    v.next_alarm = v.next_evidence = 0;
}

// Keep fixed tracker matches. Among nearby replacement tracks, use as many distinct
// visits as the observations support. A single detection can recover only one visit.
using ReturnCandidates = std::map<int, std::vector<std::pair<double, int>>>;
inline bool assign_return(int track, const ReturnCandidates &candidates, std::map<int, int> &owners,
                          std::set<int> &searched)
{
    const auto &nearby = candidates.at(track);
    for (const auto &candidate : nearby)
        if (!owners.count(candidate.second))
        {
            owners.emplace(candidate.second, track);
            return true;
        }
    for (const auto &candidate : nearby)
        if (searched.insert(candidate.second).second &&
            assign_return(owners.at(candidate.second), candidates, owners, searched))
        {
            owners.at(candidate.second) = track;
            return true;
        }
    return false;
}

inline Polygon parse_polygon(const std::string &text, cv::Size canvas)
{
    std::vector<double> values;
    const char *cur = text.c_str();
    while (*cur)
    {
        if (std::isdigit(static_cast<unsigned char>(*cur)) || *cur == '-' || *cur == '+' || *cur == '.')
        {
            char *end = nullptr;
            const double val = std::strtod(cur, &end);
            if (end != cur)
            {
                if (!std::isfinite(val))
                    return {};
                values.push_back(val);
                cur = end;
                continue;
            }
        }
        ++cur;
    }
    if (values.size() < 6 || (values.size() % 2) != 0)
        return {};
    bool normalized = true;
    for (double v : values)
        if (v < 0.0 || v > 1.0)
            normalized = false;
    Polygon poly;
    poly.reserve(values.size() / 2);
    const double sx = normalized ? static_cast<double>(canvas.width) : 1.0;
    const double sy = normalized ? static_cast<double>(canvas.height) : 1.0;
    for (size_t i = 0; i < values.size(); i += 2)
        poly.emplace_back(cvRound(values[i] * sx), cvRound(values[i + 1] * sy));
    return poly;
}

inline int update(ChannelContext *ctx, State &s, bool show_zones = false, bool show_foot_points = false)
{
    const auto *roi_platform = ctx->roi_polygon_at(roi_find(ctx, ctx->param_string("platform_roi").c_str()));
    const auto *roi_blind = ctx->roi_polygon_at(roi_find(ctx, ctx->param_string("blind_roi").c_str()));
    const cv::Size canvas = ctx->business_size();
    const std::string platform_text = roi_platform ? std::string() : ctx->param_string("platform_polygon");
    const std::string blind_text = roi_blind ? std::string() : ctx->param_string("blind_polygon");
    if (s.cached_poly_canvas != canvas || s.cached_platform_text != platform_text || s.cached_blind_text != blind_text)
    {
        s.cached_poly_canvas = canvas;
        s.cached_platform_text = platform_text;
        s.cached_blind_text = blind_text;
        s.cached_param_platform = platform_text.empty() ? Polygon{} : parse_polygon(platform_text, canvas);
        s.cached_param_blind = blind_text.empty() ? Polygon{} : parse_polygon(blind_text, canvas);
    }
    const Polygon *platform =
        roi_platform ? roi_platform : (s.cached_param_platform.size() >= 3 ? &s.cached_param_platform : nullptr);
    const Polygon *blind =
        roi_blind ? roi_blind : (s.cached_param_blind.size() >= 3 ? &s.cached_param_blind : nullptr);
    const bool geometry = platform && blind && platform != blind && *platform != *blind && platform->size() >= 3 &&
                          blind->size() >= 3 && cv::contourArea(*platform) > 1 && cv::contourArea(*blind) > 1 &&
                          (*platform)[0] != (*platform)[1];
    const uint64_t now = ctx->timestamp_ms;
    const uint64_t confirm = ctx->param_int("missing_ms");
    const uint64_t timeout = 1000ULL * ctx->param_int("timeout_sec");
    const uint64_t continuity = 1500;
    if (now < s.previous || (geometry && (s.platform != *platform || s.blind != *blind)))
    {
        s = State{};
        if (geometry)
        {
            s.platform = *platform;
            s.blind = *blind;
        }
    }
    const bool valid = geometry && ctx->infer_enabled && ctx->inference_valid && ctx->results;
    if (!valid || now - s.previous > continuity)
    {
        s.steps.clear();
        for (auto &item : s.visits)
            if (!item.second.hidden)
                clear_episode(item.second);
    }
    if (valid && !s.started)
    {
        s.started = true;
        s.initial_time = now;
    }
    const bool initial_window = valid && ctx->param_bool("initialize_visible") && now - s.initial_time <= 4000;
    s.previous = now;

    if (geometry && show_zones)
    {
        draw_poly_filled(ctx, *platform, green, 0.10);
        draw_poly_filled(ctx, *blind, amber, 0.16);
        draw_polyline(ctx, *platform, green, 2, 0.95, true);
        draw_polyline(ctx, *blind, amber, 2, 0.95, true);
        draw_line(ctx, (*platform)[0], (*platform)[1], cyan, 3);
    }

    const std::string person_csv = ctx->param_string("person_labels");
    if (person_csv != s.cached_person_csv || s.cached_person_labels.empty())
    {
        s.cached_person_csv = person_csv;
        s.cached_person_labels = ppe_guard::split_labels(person_csv);
    }
    const auto &labels = s.cached_person_labels;
    const float score = ctx->param_float("person_min_score");
    const int gate_height = ctx->param_int("gate_standing_height");
    const int machine_height = ctx->param_int("machine_standing_height");
    const int min_observed_height = ctx->param_int("min_platform_person_height");
    const double gate_x = geometry ? (platform->at(0).x + platform->at(1).x) * 0.5 : 0;
    const double machine_x = geometry ? cv::minAreaRect(*blind).center.x : 0;
    int visible = 0;
    std::map<int, Point> observed;
    bool untracked = false;
    int next_anonymous = -1;
    if (valid)
        for (const auto &r : *ctx->results)
        {
            if (!ppe_guard::matches_label(r.label, labels) || r.score < score || r.box.empty())
                continue;
            // Keep following an enrolled worker during partial occlusion; a new small fragment
            // cannot establish an additional person on the platform.
            const int height_floor = tracked(s, r.track_id) ? min_observed_height * 2 / 3 : min_observed_height;
            if (r.box.height < height_floor)
                continue;
            Point p(r.box.x + r.box.width / 2, r.box.y + r.box.height - 1);
            // A torso-only detector box ends at the railing. Estimate the floor anchor using
            // the two measured standing heights for this camera; keep a genuinely lower observed foot.
            if (gate_height > 0 && machine_height > 0)
            {
                const double fraction = std::abs(machine_x - gate_x) > 1
                                            ? std::max(0.0, std::min(1.0, (p.x - gate_x) / (machine_x - gate_x)))
                                            : 0.5;
                const int standing_height = cvRound(gate_height + fraction * (machine_height - gate_height));
                p.y = std::max(p.y, r.box.y + standing_height - 1);
            }
            const int observation = r.track_id >= 0 ? r.track_id : next_anonymous--;
            if (!observed.emplace(observation, p).second)
                continue;
            if (cv::pointPolygonTest(*platform, p, false) >= 0)
                ++visible;
            if (r.track_id < 0 && cv::pointPolygonTest(*platform, p, false) >= 0)
                untracked = true;
        }

    ReturnCandidates candidates;
    for (const auto &o : observed)
    {
        if (tracked(s, o.first) || cv::pointPolygonTest(*platform, o.second, false) < 0)
            continue;
        const auto last = s.steps.find(o.first);
        if (last != s.steps.end() && !last->second.inside && now - last->second.time <= continuity &&
            crosses_gate(last->second.point, o.second, platform->at(0), platform->at(1)))
            continue;
        for (const auto &entry : s.visits)
        {
            const Visit &v = entry.second;
            if (observed.count(v.track) || (!v.hidden && now - v.seen > continuity))
                continue;
            // A worker may first become visible on the platform side of the door outline.
            const double distance = cv::norm(o.second - v.last);
            if (distance <= 55)
                candidates[o.first].emplace_back(distance, v.id);
        }
    }
    std::vector<int> order;
    for (auto &c : candidates)
    {
        std::sort(c.second.begin(), c.second.end());
        order.push_back(c.first);
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        if ((a < 0) != (b < 0))
            return a >= 0;
        return candidates.at(a).front().first < candidates.at(b).front().first;
    });
    std::map<int, int> owners; // visit -> observation
    for (int observation : order)
    {
        std::set<int> searched;
        assign_return(observation, candidates, owners, searched);
    }
    std::map<int, int> anonymous_visits;
    for (const auto &match : owners)
    {
        Visit &v = s.visits.at(match.first);
        if (match.second < 0)
            anonymous_visits.emplace(match.second, v.id);
        else
        {
            // The first box with the replacement ID may already be across the door.
            // Carry its visit's last step so that frame can register the crossing.
            const auto previous = s.steps.find(v.track);
            if (!v.hidden && previous != s.steps.end() && now - previous->second.time <= continuity)
                s.steps[match.second] = previous->second;
            s.steps.erase(v.track);
            v.track = match.second;
        }
    }

    for (auto it = s.initial_candidates.begin(); it != s.initial_candidates.end();)
        if (!initial_window || !observed.count(it->first))
            it = s.initial_candidates.erase(it);
        else
            ++it;
    int visible_without_entry = 0;
    for (const auto &o : observed)
    {
        const int track = o.first;
        const Point p = o.second;
        const double distance = cv::pointPolygonTest(*platform, p, true);
        const bool inside = distance >= 0;
        const double door_distance = cv::pointPolygonTest(*blind, p, true);
        const bool at_blind = door_distance >= 0;
        Visit *v = tracked(s, track);
        if (track < 0)
        {
            const auto match = anonymous_visits.find(track);
            if (match == anonymous_visits.end())
                continue;
            v = &s.visits.at(match->second);
        }
        const int step_track = v ? v->track : track;
        auto prev = s.steps.find(step_track);
        const bool fresh = prev != s.steps.end() && now - prev->second.time <= continuity;
        const Point previous_point = fresh ? prev->second.point : p;
        const bool previous_inside = fresh && prev->second.inside;
        // A 3 px neutral band suppresses contact jitter. The finite first polygon edge is the staircase.
        if (std::abs(distance) >= 3)
        {
            bool crossing = fresh && prev->second.inside != inside && cv::norm(p - prev->second.point) <= 100 &&
                            crosses_gate(prev->second.point, p, platform->at(0), platform->at(1));
            bool initial_member = false;
            if (initial_window && inside && !v)
                initial_member = now - s.initial_candidates.emplace(track, now).first->second >= 1000;
            else
                s.initial_candidates.erase(track);
            if (inside && !v && (crossing || initial_member))
            {
                int id = s.next_id++;
                v = &s.visits[id];
                v->id = id;
                v->track = track;
            }
            if (crossing && !inside && v)
            {
                s.visits.erase(v->id);
                v = nullptr;
            }
            s.steps[step_track] = {p, inside, now};
        }
        else if (fresh)
            prev->second.time = now;
        if (!v)
        {
            if (inside)
                ++visible_without_entry;
            continue;
        }
        // A distant re-use of a hidden track ID cannot by itself clear an alarm.
        if (v->hidden && (!inside || (!at_blind && cv::norm(p - v->last) > 55)))
            continue;
        const bool on_return = v->hidden;
        // A jittering box at the doorway is one approach. Only a sustained, clear
        // departure rearms evidence collection; a disappearance far away never starts a timer.
        if (door_distance >= -10)
            v->last_near_door = now;
        if (on_return || (v->approaching && now - v->last_near_door >= 1000))
            clear_episode(*v);
        v->missing_at_door = door_distance >= -4;
        const bool enter_band = at_blind && !on_return && !v->approaching && fresh &&
                                cv::pointPolygonTest(*blind, previous_point, false) < 0 && previous_inside;
        if (enter_band)
            v->approaching = true;
        v->last = p;
        v->seen = now;
        if (inside && show_foot_points)
        {
            const cv::Scalar foot_color = at_blind ? amber : green;
            draw_rect(ctx, {p.x - 3, p.y - 5, 6, 10}, foot_color, -1, 0.92);
            draw_rect(ctx, {p.x - 5, p.y - 8, 10, 16}, text_primary, 1, 0.75);
        }
        if (at_blind && v->approaching && v->evidence.empty() && now >= v->next_evidence)
        {
            if (show_foot_points)
                draw_circle(ctx, p, 6, amber, 2);
            EventRequest e;
            e.event_type = "machine_entry_evidence";
            e.message = "人员到达机台盲区边界";
            e.fields = {event_field("visit_id", v->id), event_field("track_id", v->track),
                        event_field("frame_id", ctx->frame_id)};
            auto result = report_event(ctx, e);
            if (result.accepted() && result.status != EventReportStatus::CREATED_MEDIA_FAILED)
                v->evidence = result.event_id;
            v->next_evidence = now + 1000;
        }
    }
    for (auto it = s.steps.begin(); it != s.steps.end();)
        if (now - it->second.time > continuity)
            it = s.steps.erase(it);
        else
            ++it;

    int hidden = 0, alarms = 0, missing_elsewhere = 0;
    uint64_t longest = 0;
    for (auto &entry : s.visits)
    {
        Visit &v = entry.second;
        if (valid && !observed.count(v.track) && v.approaching && v.missing_at_door && !v.hidden)
        {
            if (v.seen != now && now - v.seen >= confirm)
                v.hidden = true;
        }
        if (v.hidden)
        {
            ++hidden;
            longest = std::max(longest, now - v.seen);
            if (now - v.seen >= timeout)
                ++alarms;
        }
        else if (valid && !observed.count(v.track) && now - v.seen >= confirm)
            ++missing_elsewhere;
    }
    if (geometry && alarms > 0)
    {
        draw_poly_filled(ctx, *blind, red, 0.24);
        draw_polyline(ctx, *blind, red, 2, 1.0, true);
    }

    std::vector<std::pair<int, uint64_t>> active_hidden;
    for (const auto &entry : s.visits)
        if (entry.second.hidden)
            active_hidden.emplace_back(entry.second.id, now - entry.second.seen);

    const bool attention = !geometry || !valid || untracked || missing_elsewhere || visible_without_entry;
    const cv::Scalar accent = alarms > 0 ? red : (hidden > 0 || attention) ? amber : status_green;
    const std::string header = !geometry               ? "机台监测 · 请校准区域"
                               : !valid                ? "机台监测 · 推理中断"
                               : alarms > 0            ? "机台报警 · 滞留超时"
                               : untracked             ? "机台监测 · 跟踪待确认"
                               : missing_elsewhere     ? "机台监测 · 位置待核实"
                               : visible_without_entry ? "机台监测 · 入场待核实"
                               : hidden > 0            ? "机台监测 · 机内计时"
                                                       : "机台监测 · 正常";
    const cv::Scalar header_color = alarms > 0 ? red : (hidden > 0 || attention) ? amber : text_primary;

    const int shown_hidden = std::min(static_cast<int>(active_hidden.size()), 4);
    const int hidden_rows_h = shown_hidden > 0 ? (6 + 20 * shown_hidden) : 0;
    const int legend_h = show_zones ? 26 : 0;
    const int card_x = std::max(8, ctx->business_size().width - hud_width - hud_margin_right);
    const int card_y = hud_top;
    const int card_h = 146 + hidden_rows_h + legend_h;

    // Unified right-top dark-glass card (leaves top-left camera timestamp completely clear).
    draw_rect(ctx, {card_x, card_y, hud_width, card_h}, hud_bg, -1, 0.76);
    draw_rect(ctx, {card_x, card_y, hud_width, card_h}, alarms > 0 ? red : hud_border, 1, alarms > 0 ? 0.95 : 0.65);
    draw_rect(ctx, {card_x, card_y, 3, card_h}, accent, -1, 0.95);

    draw_rect(ctx, {card_x + 11, card_y + 13, 5, 9}, accent, -1, 1.0);
    hud_text(ctx, header, {card_x + 21, card_y + 24}, header_color, 0.41, 1);
    draw_line(ctx, {card_x + 10, card_y + 34}, {card_x + hud_width - 10, card_y + 34}, hud_divider, 1);

    const int col_x[3] = {card_x + 12, card_x + 63, card_x + 114};
    hud_text(ctx, "平台人数", {col_x[0], card_y + 54}, text_muted, 0.33, 1);
    hud_text(ctx, "平台可见", {col_x[1], card_y + 54}, text_muted, 0.33, 1);
    hud_text(ctx, "机内盲区", {col_x[2], card_y + 54}, text_muted, 0.33, 1);

    const std::string present_str = std::to_string(s.visits.size());
    const std::string visible_str = valid ? std::to_string(visible) : "--";
    const std::string hidden_str = std::to_string(hidden);
    const auto num_offset = [](const std::string &v) { return v.size() <= 1 ? 14 : 9; };

    hud_text(ctx, present_str, {col_x[0] + num_offset(present_str), card_y + 88}, text_primary, 0.60, 2);
    hud_text(ctx, visible_str, {col_x[1] + num_offset(visible_str), card_y + 88}, text_secondary, 0.60, 2);
    hud_text(ctx, hidden_str, {col_x[2] + num_offset(hidden_str), card_y + 88},
             alarms > 0 ? red : hidden > 0 ? amber : text_muted, 0.60, 2);

    draw_line(ctx, {card_x + 10, card_y + 98}, {card_x + hud_width - 10, card_y + 98}, hud_divider, 1);

    const cv::Scalar timer_color = alarms > 0 ? red : hidden > 0 ? amber : text_muted;
    hud_text(ctx,
             "机内计时  " + std::to_string(longest / 1000) + " / " + std::to_string(timeout / 1000) + " 秒",
             {card_x + 12, card_y + 119}, timer_color, 0.35, 1);

    const int bar_x = card_x + 12;
    const int bar_y = card_y + 128;
    const int bar_w = hud_width - 22;
    draw_rect(ctx, {bar_x, bar_y, bar_w, 6}, bar_track, -1, 0.90);
    if (hidden > 0 && timeout > 0)
    {
        const double ratio = std::min(1.0, static_cast<double>(longest) / static_cast<double>(timeout));
        const int fill_w = std::max(4, static_cast<int>(std::lround(bar_w * ratio)));
        draw_rect(ctx, {bar_x, bar_y, fill_w, 6}, alarms > 0 ? red : amber, -1, 0.95);
    }

    for (int r = 0; r < shown_hidden; ++r)
    {
        const auto &item = active_hidden[static_cast<size_t>(r)];
        hud_text(ctx, "#" + std::to_string(item.first) + "  盲区滞留  " + std::to_string(item.second / 1000) + " 秒",
                 {card_x + 12, card_y + 154 + 20 * r}, item.second >= timeout ? red : amber, 0.34, 1);
    }

    if (show_zones)
    {
        const int leg_y = card_y + 144 + hidden_rows_h;
        draw_line(ctx, {card_x + 10, leg_y}, {card_x + hud_width - 10, leg_y}, hud_divider, 1);
        draw_rect(ctx, {card_x + 12, leg_y + 10, 7, 6}, green, -1, 0.95);
        hud_text(ctx, "平台", {card_x + 22, leg_y + 18}, text_muted, 0.30, 1);
        draw_rect(ctx, {card_x + 62, leg_y + 10, 7, 6}, cyan, -1, 0.95);
        hud_text(ctx, "楼梯口", {card_x + 72, leg_y + 18}, text_muted, 0.30, 1);
        draw_rect(ctx, {card_x + 118, leg_y + 10, 7, 6}, amber, -1, 0.95);
        hud_text(ctx, "盲区", {card_x + 128, leg_y + 18}, text_muted, 0.30, 1);
    }

    for (auto &entry : s.visits)
    {
        Visit &v = entry.second;
        if (!v.hidden)
            continue;
        const uint64_t elapsed = now - v.seen;
        if (!valid || elapsed < timeout || v.reported || now < v.next_alarm)
            continue;
        EventRequest e;
        e.event_type = "machine_blind_timeout";
        e.message = "机床盲区人员滞留超时";
        e.fields = {event_field("visit_id", v.id), event_field("track_id", v.track), event_field("dwell_ms", elapsed),
                    event_field("entry_event_id", v.evidence), event_field("present_count", s.visits.size())};
        v.reported = report_event(ctx, e).accepted();
        v.next_alarm = now + 1000;
    }
    ctx->publish_int("visible_count", valid ? visible : -1);
    ctx->publish_int("present_count", s.visits.size());
    ctx->publish_int("hidden_count", hidden);
    ctx->publish_int("alarm_count", alarms);
    ctx->publish_bool("observation_valid", valid);
    return card_y + card_h;
}
} // namespace machine_presence
