#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <rga/im2d.h>
#include <rknn_api.h>

namespace model_io
{
/** @brief 为模型的 RGB888 NHWC UINT8 输入分配 RKNN 零拷贝 DMA 内存并预缓存 RGA dst handle。 */
inline bool init_zero_copy_rgb_input(rknn_context ctx, const rknn_tensor_attr &in_attr, int model_w, int model_h,
                                     const char *tag, rknn_tensor_mem *&in_mem, int &input_rga_handle,
                                     uint32_t *copy_size_out = nullptr)
{
    const uint32_t rgb_bytes = static_cast<uint32_t>(model_w * model_h * 3);
    if (copy_size_out)
        *copy_size_out = rgb_bytes;

    const uint32_t alloc_size = std::max(rgb_bytes, in_attr.size_with_stride);
    in_mem = rknn_create_mem(ctx, alloc_size);
    if (!in_mem || !in_mem->virt_addr)
    {
        if (in_mem)
            rknn_destroy_mem(ctx, in_mem);
        in_mem = nullptr;
        printf("[%s] zero-copy input disabled: rknn_create_mem failed\n", tag);
        return false;
    }

    rknn_tensor_attr io_attr = in_attr;
    io_attr.index = 0;
    io_attr.type = RKNN_TENSOR_UINT8;
    io_attr.fmt = RKNN_TENSOR_NHWC;
    io_attr.pass_through = 0;
    io_attr.h_stride = 0;

    const int ret = rknn_set_io_mem(ctx, in_mem, &io_attr);
    if (ret < 0)
    {
        printf("[%s] zero-copy input disabled: rknn_set_io_mem failed(%d)\n", tag, ret);
        rknn_destroy_mem(ctx, in_mem);
        in_mem = nullptr;
        return false;
    }

    im_handle_param_t rga_dst_param{};
    rga_dst_param.width = static_cast<uint32_t>(model_w);
    rga_dst_param.height = static_cast<uint32_t>(model_h);
    rga_dst_param.format = RK_FORMAT_RGB_888;
    input_rga_handle = static_cast<int>(importbuffer_fd(in_mem->fd, &rga_dst_param));
    if (input_rga_handle == 0)
        printf("[%s] Warning: RGA dst handle cache failed, will import per-frame\n", tag);
    else
        printf("[%s] zero-copy input enabled, mem=%u bytes, fd=%d, RGA handle=%d\n", tag, alloc_size, in_mem->fd,
               input_rga_handle);

    return true;
}
} // namespace model_io
