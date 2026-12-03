#pragma once
#include "vision/models/detection_geometry.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <string>
#include <vector>

/*======================== 通用 LetterBox 信息 ========================*/
struct LetterBoxInfo
{
    float ratio = 1.0f;
    int dw = 0;
    int dh = 0;
};

/*======================== 量化工具函数 ========================*/

// 通用激活函数
inline float sigmoid(float x)
{
    return 1.0f / (1.0f + expf(-x));
}

// 量化工具
inline int32_t clip(float val, float min, float max)
{
    return val <= min ? min : (val >= max ? max : val);
}

inline int8_t qnt_f32_to_affine(float f32, int32_t zp, float scale)
{
    return (int8_t)clip((f32 / scale) + zp, -128, 127);
}

inline float deqnt_affine_to_f32(int8_t qnt, int32_t zp, float scale)
{
    return ((float)qnt - (float)zp) * scale;
}

// 标签加载
inline void load_label_file(const std::string &path, std::vector<std::string> &labels, bool required = false)
{
    labels.clear();
    std::ifstream ifs(path);
    if (!ifs.is_open())
    {
        if (required)
            throw std::runtime_error("cannot open labels: " + path);
        return;
    }
    std::string line;
    while (std::getline(ifs, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            labels.push_back(line);
    }
}

// CPU 预处理：BGR 图像 letterbox + RGB 转换（优先复用调用方缓冲区）
inline void letterbox_bgr_to_rgb(const cv::Mat &img, int dst_w, int dst_h, const cv::Scalar &border, bool round_size,
                                 LetterBoxInfo &lb, cv::Mat &out_rgb, cv::Mat *resized_scratch = nullptr)
{
    if (img.cols == dst_w && img.rows == dst_h)
    {
        lb.ratio = 1.0f;
        lb.dw = 0;
        lb.dh = 0;
        cv::cvtColor(img, out_rgb, cv::COLOR_BGR2RGB);
        return;
    }

    const float r = std::min(static_cast<float>(dst_w) / img.cols, static_cast<float>(dst_h) / img.rows);
    const int nw = round_size ? std::max(1, static_cast<int>(std::round(img.cols * r))) : static_cast<int>(img.cols * r);
    const int nh = round_size ? std::max(1, static_cast<int>(std::round(img.rows * r))) : static_cast<int>(img.rows * r);
    lb.ratio = r;
    lb.dw = (dst_w - nw) / 2;
    lb.dh = (dst_h - nh) / 2;

    cv::Mat local_resized;
    cv::Mat &resized = resized_scratch ? *resized_scratch : local_resized;
    cv::resize(img, resized, cv::Size(nw, nh));
    out_rgb.create(dst_h, dst_w, CV_8UC3);
    out_rgb.setTo(border);
    resized.copyTo(out_rgb(cv::Rect(lb.dw, lb.dh, nw, nh)));
    cv::cvtColor(out_rgb, out_rgb, cv::COLOR_BGR2RGB);
}
