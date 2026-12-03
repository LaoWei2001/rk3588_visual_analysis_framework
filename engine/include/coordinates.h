/** @file coordinates.h
 * @brief 统一业务坐标：ROI、检测结果与绘图共用的画布尺寸。
 * 功能索引与用法见同目录 README.md。
 */
#pragma once

#include <cmath>
#include <opencv2/core.hpp>

/* 完整视频的稳定业务画布；与模型输入尺寸、原图分辨率独立。
 * 像素距离/面积阈值、ROI、跟踪和绘图均以此为基准。不可随模型热切换改变。 */
namespace business_coordinates
{
constexpr int WIDTH = 640;
constexpr int HEIGHT = 640;

/** @brief 返回固定业务尺寸 640×640，与模型和原图尺寸无关。
 * 示例：
 * @code
 * cv::Size size = business_coordinates::size();
 * @endcode
 */
inline cv::Size size()
{
    return cv::Size(WIDTH, HEIGHT);
}
/** @brief 返回业务中心 (320,320)，不获取图像。
 * 示例：
 * @code
 * cv::Point center = business_coordinates::center();
 * @endcode
 */
inline cv::Point center()
{
    return cv::Point(WIDTH / 2, HEIGHT / 2);
}

namespace detail
{
inline int scale_coord(int value, int num, int den)
{
    return static_cast<int>(std::lround(static_cast<double>(value) * num / den));
}

inline cv::Point scale_point(const cv::Point &pt, int num_x, int den_x, int num_y, int den_y)
{
    return cv::Point(scale_coord(pt.x, num_x, den_x), scale_coord(pt.y, num_y, den_y));
}

inline cv::Rect scale_rect(const cv::Rect &rect, int num_x, int den_x, int num_y, int den_y)
{
    const int x1 = scale_coord(rect.x, num_x, den_x);
    const int y1 = scale_coord(rect.y, num_y, den_y);
    const int x2 = scale_coord(rect.x + rect.width, num_x, den_x);
    const int y2 = scale_coord(rect.y + rect.height, num_y, den_y);
    return cv::Rect(x1, y1, x2 - x1, y2 - y1);
}
} // namespace detail

/** @brief 将 640×640 业务坐标点换算到原图坐标；原图尺寸无效时原样返回。 */
inline cv::Point to_source_point(const cv::Point &pt, int src_width, int src_height)
{
    return (src_width > 0 && src_height > 0) ? detail::scale_point(pt, src_width, WIDTH, src_height, HEIGHT) : pt;
}

/** @brief 将 640×640 业务矩形框换算到原图坐标；原图尺寸无效时原样返回。 */
inline cv::Rect to_source_rect(const cv::Rect &rect, int src_width, int src_height)
{
    return (src_width > 0 && src_height > 0) ? detail::scale_rect(rect, src_width, WIDTH, src_height, HEIGHT) : rect;
}

/** @brief 将原图坐标点换算到 640×640 业务坐标；原图尺寸无效时原样返回。 */
inline cv::Point to_business_point(const cv::Point &pt, int src_width, int src_height)
{
    return (src_width > 0 && src_height > 0) ? detail::scale_point(pt, WIDTH, src_width, HEIGHT, src_height) : pt;
}

/** @brief 将原图矩形框换算到 640×640 业务坐标；原图尺寸无效时原样返回。 */
inline cv::Rect to_business_rect(const cv::Rect &rect, int src_width, int src_height)
{
    return (src_width > 0 && src_height > 0) ? detail::scale_rect(rect, WIDTH, src_width, HEIGHT, src_height) : rect;
}
} // namespace business_coordinates
