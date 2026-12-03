#include "context_access.h"
#include <channel.h>
#include <drawing.h>

/*======================== 绘制辅助函数实现 ========================*/
void draw_rect(ChannelContext *ctx, const cv::Rect &rect, const cv::Scalar &color, int thickness, double alpha,
               DrawCommand::Target target)
{
    if (auto *cmds = ctx ? VisionContextAccess::drawing(*ctx) : nullptr)
        draw_rect(*cmds, rect, color, thickness, alpha, target);
}

void draw_circle(ChannelContext *ctx, const cv::Point &center, int radius, const cv::Scalar &color, int thickness,
                 double alpha, DrawCommand::Target target)
{
    if (auto *cmds = ctx ? VisionContextAccess::drawing(*ctx) : nullptr)
        draw_circle(*cmds, center, radius, color, thickness, alpha, target);
}

void draw_line(ChannelContext *ctx, const cv::Point &pt1, const cv::Point &pt2, const cv::Scalar &color, int thickness,
               DrawCommand::Target target)
{
    if (auto *cmds = ctx ? VisionContextAccess::drawing(*ctx) : nullptr)
        draw_line(*cmds, pt1, pt2, color, thickness, target);
}

void draw_text(ChannelContext *ctx, const char *text, const cv::Point &pos, const cv::Scalar &color, double font_scale,
               int thickness, DrawCommand::Target target, bool shadow_enabled, const cv::Scalar &shadow_color,
               int shadow_width, bool align_right)
{
    if (!text)
        return;
    if (auto *cmds = ctx ? VisionContextAccess::drawing(*ctx) : nullptr)
        draw_text(*cmds, text, pos, color, font_scale, thickness, target, shadow_enabled, shadow_color, shadow_width,
                  align_right);
}

bool blend_display_mask(ChannelContext *ctx, const cv::Mat &mask, const cv::Scalar &color, double alpha)
{
    if (!ctx || !VisionContextAccess::has_canvas(*ctx) || mask.empty() || mask.type() != CV_8UC1 || alpha <= 0.0)
        return false;
    return vision::blend_mask(ctx->display_canvas(), mask, color, alpha);
}

void draw_polyline(ChannelContext *ctx, const std::vector<cv::Point> &points, const cv::Scalar &color, int thickness,
                   double alpha, bool closed, DrawCommand::Target target)
{
    if (auto *cmds = ctx ? VisionContextAccess::drawing(*ctx) : nullptr)
        draw_polyline(*cmds, points, color, thickness, alpha, closed, target);
}

void draw_poly_filled(ChannelContext *ctx, const std::vector<cv::Point> &points, const cv::Scalar &color, double alpha,
                      DrawCommand::Target target)
{
    if (auto *cmds = ctx ? VisionContextAccess::drawing(*ctx) : nullptr)
        draw_poly_filled(*cmds, points, color, alpha, target);
}
