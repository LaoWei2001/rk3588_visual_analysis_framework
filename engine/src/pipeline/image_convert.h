#pragma once

#include "pipeline/frame_transform.h"
#include <cstddef>
#include <opencv2/opencv.hpp>

/** 计算 RK_FORMAT_NV12/NV21/BGR/RGB 原始缓冲区字节数，未知格式或非正步长返回 0。 */
inline size_t raw_frame_byte_size(int format, int stride_w, int stride_h)
{
    if (stride_w <= 0 || stride_h <= 0)
        return 0;
    const size_t pixels = static_cast<size_t>(stride_w) * static_cast<size_t>(stride_h);
    if (format == RK_FORMAT_YCbCr_420_SP || format == RK_FORMAT_YCrCb_420_SP)
        return pixels * 3U / 2U;
    if (format == RK_FORMAT_BGR_888 || format == RK_FORMAT_RGB_888)
        return pixels * 3U;
    return 0;
}

/**
 * @brief Unified fallback for converting raw frames (NV12/NV21/RGB/BGR) to standard BGR Mat
 * @param pSrcData Raw image data
 * @param srcW Valid width
 * @param srcH Valid height
 * @param srcStrH Horizontal stride
 * @param srcStrV Vertical stride
 * @param srcFmt RK_FORMAT_* enum or equivalent pixel format
 * @param out Output BGR Mat
 * @return true if successful
 */
bool convert_raw_to_bgr(const void *pSrcData, int srcW, int srcH, int srcStrH, int srcStrV, int srcFmt, cv::Mat &out);
