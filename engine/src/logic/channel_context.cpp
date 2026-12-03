/** @file channel_context.cpp 通道上下文的图片访问、参数读取和业务变量发布。 */
#include "context_access.h"
#include <channel.h>
#include <opencv2/imgproc.hpp>
#include <parameters.h>
#include <stdexcept>
#include <utility>

const cv::Mat *ChannelContext::business_frame() const
{
    return business_frame_getter ? business_frame_getter(frame_getter_opaque) : nullptr;
}

const cv::Mat *ChannelContext::source_frame() const
{
    return source_frame_getter ? source_frame_getter(frame_getter_opaque) : nullptr;
}

bool ChannelContext::replace_display_frame(cv::Mat frame)
{
    if (!canvas || !show_canvas || frame.empty() || frame.depth() != CV_8U)
        return false;

    if (frame.channels() == 3)
    {
        /* cv::Mat 按引用计数持有像素；这里移动 Mat 头，不深拷贝整帧。 */
        *canvas = std::move(frame);
    }
    else if (frame.channels() == 1)
    {
        cv::cvtColor(frame, *canvas, cv::COLOR_GRAY2BGR);
    }
    else if (frame.channels() == 4)
    {
        cv::cvtColor(frame, *canvas, cv::COLOR_BGRA2BGR);
    }
    else
    {
        return false;
    }

    *show_canvas = !canvas->empty();
    return *show_canvas;
}

/* 取可写显示画布: 首次调用以当前帧为底克隆一张可写副本，并标记"本帧用它当显示底图"。
 * 之后随意 cv:: 处理(滤镜/贴图/putText 等)；中文叠加用 draw_text(走 draw_cmds, 会叠在它上面)。 */
cv::Mat &ChannelContext::display_canvas()
{
    if (!canvas || !show_canvas)
        throw std::logic_error("display_canvas requires a bound LogicSession or runtime context");
    const cv::Mat *frame = business_frame();
    if (canvas->empty() && frame && !frame->empty())
        *canvas = frame->clone();
    *show_canvas = true;
    return *canvas;
}

/* unix_ms(epoch 毫秒)→ 本地时区时间串。localtime_r 线程安全(logic 在 worker 线程跑)。 */
std::string ChannelContext::time_str() const
{
    return VisionContextAccess::format_unix_ms(unix_ms);
}

std::string GlobalContext::time_str() const
{
    return VisionContextAccess::format_unix_ms(unix_ms);
}

namespace
{
template <typename Ctx> bool ctx_has_param(const Ctx &ctx, const char *key)
{
    const auto *params = VisionContextAccess::parameters(ctx);
    return params && params->has(key);
}

template <typename Ctx, typename T, typename Method>
bool ctx_read_param(const Ctx &ctx, const char *key, T *out, Method fn)
{
    const auto *params = VisionContextAccess::parameters(ctx);
    return params && (params->*fn)(key, out);
}

template <typename Ctx, typename T, typename Method>
T ctx_param_or(const Ctx &ctx, const char *key, T fallback, Method fn)
{
    T out = fallback;
    return ctx_read_param(ctx, key, &out, fn) ? out : fallback;
}
} // namespace

/*======================== 模块专有参数访问 (ChannelContext / GlobalContext 共用) ========================*/
bool ChannelContext::has_param(const char *key) const
{
    return ctx_has_param(*this, key);
}
bool ChannelContext::read_param_float(const char *key, float *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_float);
}
bool ChannelContext::read_param_int(const char *key, int64_t *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_int);
}
bool ChannelContext::read_param_bool(const char *key, bool *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_bool);
}
bool ChannelContext::read_param_string(const char *key, std::string *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_string);
}
bool ChannelContext::read_param_json(const char *key, std::string *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_json);
}
float ChannelContext::param_float(const char *key) const
{
    return param_float(key, 0.0f);
}
float ChannelContext::param_float(const char *key, float fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_float);
}
int64_t ChannelContext::param_int(const char *key) const
{
    return param_int(key, 0);
}
int64_t ChannelContext::param_int(const char *key, int64_t fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_int);
}
bool ChannelContext::param_bool(const char *key) const
{
    return param_bool(key, false);
}
bool ChannelContext::param_bool(const char *key, bool fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_bool);
}
std::string ChannelContext::param_string(const char *key) const
{
    return param_string(key, std::string());
}
std::string ChannelContext::param_string(const char *key, const std::string &fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_string);
}
std::string ChannelContext::param_json(const char *key) const
{
    return param_json(key, std::string());
}
std::string ChannelContext::param_json(const char *key, const std::string &fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_json);
}

bool GlobalContext::has_param(const char *key) const
{
    return ctx_has_param(*this, key);
}
bool GlobalContext::read_param_float(const char *key, float *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_float);
}
bool GlobalContext::read_param_int(const char *key, int64_t *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_int);
}
bool GlobalContext::read_param_bool(const char *key, bool *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_bool);
}
bool GlobalContext::read_param_string(const char *key, std::string *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_string);
}
bool GlobalContext::read_param_json(const char *key, std::string *out) const
{
    return ctx_read_param(*this, key, out, &LogicParameterSet::try_get_json);
}
float GlobalContext::param_float(const char *key) const
{
    return param_float(key, 0.0f);
}
float GlobalContext::param_float(const char *key, float fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_float);
}
int64_t GlobalContext::param_int(const char *key) const
{
    return param_int(key, 0);
}
int64_t GlobalContext::param_int(const char *key, int64_t fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_int);
}
bool GlobalContext::param_bool(const char *key) const
{
    return param_bool(key, false);
}
bool GlobalContext::param_bool(const char *key, bool fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_bool);
}
std::string GlobalContext::param_string(const char *key) const
{
    return param_string(key, std::string());
}
std::string GlobalContext::param_string(const char *key, const std::string &fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_string);
}
std::string GlobalContext::param_json(const char *key) const
{
    return param_json(key, std::string());
}
std::string GlobalContext::param_json(const char *key, const std::string &fallback) const
{
    return ctx_param_or(*this, key, fallback, &LogicParameterSet::try_get_json);
}

void ChannelContext::publish_string(const char *key, const std::string &value) const
{
    if (outputs)
        outputs->set_string(key, value);
}

void ChannelContext::publish_number(const char *key, double value) const
{
    if (outputs)
        outputs->set_number(key, value);
}

void ChannelContext::publish_int(const char *key, int64_t value) const
{
    if (outputs)
        outputs->set_int(key, value);
}

void ChannelContext::publish_bool(const char *key, bool value) const
{
    if (outputs)
        outputs->set_bool(key, value);
}

void ChannelContext::publish_json(const char *key, const std::string &json) const
{
    if (outputs)
        outputs->set_json(key, json);
}
