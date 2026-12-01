#include "pch.h"
#include "genshin.screen.h"
#include "genshin.minimap.h"
#include <chrono>

namespace TianLi::Genshin {
    void init_screen_frames(GenshinScreen& out_genshin_screen);

    /**
     * @brief 黑边检测
     * @param horizontal 水平方向黑边宽度 
     * @param vertical 垂直方向黑边宽度
     * @return 检测到黑边返回true，未检测到黑边返回false
     */
    inline bool detect_black_border(const cv::Mat& mat, int& horizontal, int& vertical)
    {
        //先检查垂直黑边（最有可能出现）
        int min_line = 0;
        int max_line = mat.rows / 4 + 1;
        //大部分情况下无黑边，先检测第一行
        int cur_line = 0;

        while (min_line < max_line - 1)
        {
            uint8_t u8_max_val = 0;
            float f_max_val = 0;

            int channels = mat.channels();
            int channels_col = std::min(channels,3);

            int off = mat.cols / 2 - 120;
            for (int i = off; i < off + 240; i++)
            {
                if (mat.depth() == CV_8U)
                {
                    for (int c = 0; c < channels_col; c++)
                    {
                        u8_max_val = std::max(u8_max_val, mat.ptr<uint8_t>(cur_line)[i * channels + c]);
                    }
                }

                else if (mat.depth() == CV_32F)
                {
                    for (int c = 0; c < channels_col; c++)
                    {
                        f_max_val = std::max(f_max_val, mat.ptr<float>(cur_line)[i * channels + c]);
                    }
                }
            }
            if (u8_max_val > 16 || f_max_val > 0.00224)      //按线性亮度算
            {
                max_line = cur_line;
            }
            else {
                min_line = cur_line;
            }
            cur_line = (max_line + min_line) / 2;
        }

        vertical = cur_line;

        //再检查水平黑边
        min_line = 0;
        max_line = mat.cols / 4 + 1;
        //大部分情况下无黑边，先检测第一行
        cur_line = 0;

        while (min_line < max_line - 1)
        {
            uint8_t u8_max_val = 0;
            float f_max_val = 0;

            int channels = mat.channels();
            int channels_col = std::min(channels, 3);

            int off = mat.rows / 2 - 120;
            for (int i = off; i < off + 240; i++)
            {
                if (mat.depth() == CV_8U)
                {
                    for (int c = 0; c < channels_col; c++)
                    {
                        u8_max_val = std::max(u8_max_val, mat.ptr<uint8_t>(i)[cur_line * channels + c]);
                    }
                }

                else if (mat.depth() == CV_32F)
                {
                    for (int c = 0; c < channels_col; c++)
                    {
                        f_max_val = std::max(f_max_val, mat.ptr<float>(i)[cur_line * channels + c]);
                    }
                }

            }
            if (u8_max_val > 16 || f_max_val > 0.00224)      //按线性亮度算
            {
                max_line = cur_line;
            }
            else {
                min_line = cur_line;
            }
            cur_line = (max_line + min_line) / 2;
        }

        horizontal = cur_line;
        if (horizontal == 0 && vertical == 0)
        {
            return false;
        }

        return true;
    }

    /**
     * @brief 计算16:9有效区域（原神客户端左上角对齐）
     */
    inline cv::Size2i get_effective_size(int width, int height)
    {
        const float ratio = static_cast<float>(width) / static_cast<float>(height);
        if (ratio > (16.0f / 9.0f))
        {
            width = static_cast<int>(height * (16.0f / 9.0f));
        }
        else if (ratio < (16.0f / 9.0f))
        {
            height = static_cast<int>(width * (9.0f / 16.0f));
        }
        return { width, height };
    }

    /**
     * @brief 从 HDR 帧左上角 ROI 采样白点值（只扫 R 通道）
     */
    inline double detect_white_point(const cv::Mat& hdr_rgba)
    {
        CV_Assert(hdr_rgba.channels() == 4 && hdr_rgba.depth() == CV_32F);
        const int W = hdr_rgba.cols;
        const int H = hdr_rgba.rows;
        const cv::Rect tl_roi(0, 0, static_cast<int>(W * 0.22), static_cast<int>(H * 0.22));

        cv::Mat roi_view(hdr_rgba, tl_roi);
        cv::Mat r_chan(roi_view.size(), CV_32FC1);
        int from_to[] = { 0, 0 };
        cv::mixChannels(&roi_view, 1, &r_chan, 1, from_to, 1);
        double max_val;
        cv::minMaxLoc(r_chan, nullptr, &max_val);
        return (std::min)(max_val, 6.0);
    }

    /**
     * @brief HDR→SDR 色调映射（单 ROI）
     * @param hdr_rgba  输入 RGBA 32F/16F 图像（ROI 视图）
     * @param white_point 白点值
     * @return          BGRA 8UC4 SDR 图像
     */
    cv::Mat tone_map_hdr_to_sdr(const cv::Mat& hdr_rgba, double white_point)
    {
        CV_Assert(hdr_rgba.channels() == 4);

        cv::Mat hdr_float;
        if (hdr_rgba.depth() == CV_16F || hdr_rgba.depth() != CV_32F)
            hdr_rgba.convertTo(hdr_float, CV_32F);
        else
            hdr_float = hdr_rgba;

        const float inv_max = 1.0f / static_cast<float>(white_point);
        const float gamma   = 1.0f / 2.2f;

        hdr_float.forEach<cv::Vec4f>([inv_max, gamma](cv::Vec4f& p, const int*) {
            p[0] = std::pow(p[0] * inv_max, gamma);   // B
            p[1] = std::pow(p[1] * inv_max, gamma);   // G
            p[2] = std::pow(p[2] * inv_max, gamma);   // R
            p[3] = 1.0f;
        });

        cv::Mat sdr_bgra;
        hdr_float.convertTo(sdr_bgra, CV_8UC4, 255.0);
        cv::cvtColor(sdr_bgra, sdr_bgra, cv::COLOR_RGBA2BGRA);
        return sdr_bgra;
    }

    /**
     * @brief 预处理原始帧（仅处理非 HDR 路径：alpha 剥离 + 亮度提升）
     */
    void preprocess_raw_frame(cv::Mat& mat);

    bool get_genshin_screen(const GenshinHandle& genshin_handle, GenshinScreen& out_genshin_screen,
                            GenshinMinimap* out_minimap)
    {
        static HBITMAP hBmp;

        auto& giRect = genshin_handle.rect;
        auto& giRectClient = genshin_handle.rect_client;
        auto& giFrame = out_genshin_screen.img_screen;

        auto now_time = std::chrono::system_clock::now();

        static bool s_minimap_is_found = false;     //是否识别到地图，用于跳过部分初始化步骤

        if (std::chrono::duration_cast<std::chrono::milliseconds>(now_time - out_genshin_screen.last_time).count() > 20 || giFrame.empty())
        {
            out_genshin_screen.last_time = now_time;
            cv::Mat raw_frame;
            if (!genshin_handle.config.frame_source->get_frame(raw_frame))
            {
                return false;
            }

            if (raw_frame.depth() == CV_16F)
            {
                raw_frame.convertTo(raw_frame, CV_32F);
            }

            //先做黑边检测，预处理黑边
            static int black_border_h{}, black_border_v{};
            static bool need_clip = false;
            static cv::Size2i clip_size = genshin_handle.size_frame;

            if (!s_minimap_is_found)
            {
                need_clip = detect_black_border(raw_frame, black_border_h, black_border_v);
            }


            if (need_clip)
            {
                raw_frame = raw_frame(cv::Rect2i(black_border_h, black_border_v,
                    raw_frame.cols - 2 * black_border_h, raw_frame.rows - 2 * black_border_v));

                //修正size_frame
                float fx = static_cast<float>(raw_frame.cols) / raw_frame.rows;
                if (fx >= 16.0f / 9.0f)
                {
                    //宽型
                    clip_size.height = 1080;
                    clip_size.width = 1080 * fx;
                }
                else
                {
                    //高型
                    clip_size.height = 1920 / fx;
                    clip_size.width = 1920;
                }
            }
            cv::resize(raw_frame, giFrame, clip_size);

            // 高分辨率手柄小地图：有效分辨率大于缩放后分辨率的120%时（宽型高度>1296，高型宽度>2304），
            // 单独缓存 minimap maybe 区域，并预先缩放到缩放后区域的120%，
            // 供手柄专用UI截取小地图时直接得到标准键鼠尺寸
            out_genshin_screen.imgs.minimap_maybe_hires.release();
            out_genshin_screen.imgs.minimap_maybe_hires_scale = 1.0f;
            const bool is_wide_screen = static_cast<float>(raw_frame.cols) / raw_frame.rows >= (16.0f / 9.0f);
            const bool is_hires_resolution = is_wide_screen
                ? raw_frame.rows * 5 > clip_size.height * 6
                : raw_frame.cols * 5 > clip_size.width * 6;
            if (is_hires_resolution)
            {
                const cv::Size2i effective_size = get_effective_size(raw_frame.cols, raw_frame.rows);
                cv::Rect minimap_maybe_roi(0, 0, effective_size.width / 4, effective_size.height / 4);
                if (minimap_maybe_roi.width > 0 && minimap_maybe_roi.height > 0)
                {
                    // 标准键鼠尺寸是手柄尺寸的120%，预缩放后手柄UI小地图截取即为标准尺寸
                    const cv::Size2i scaled_effective_size = get_effective_size(clip_size.width, clip_size.height);
                    const int scaled_maybe_width = scaled_effective_size.width / 4;
                    const int scaled_maybe_height = scaled_effective_size.height / 4;
                    const float hires_prescale = 1.0f / out_genshin_screen.config.controller_ui_scale;
                    const cv::Size2i hires_size(
                        cvRound(scaled_maybe_width * hires_prescale),
                        cvRound(scaled_maybe_height * hires_prescale));

                    cv::resize(raw_frame(minimap_maybe_roi), out_genshin_screen.imgs.minimap_maybe_hires,
                        hires_size, 0.0, 0.0, cv::INTER_AREA);
                    out_genshin_screen.imgs.minimap_maybe_hires_scale =
                        static_cast<float>(hires_size.width) / static_cast<float>(scaled_maybe_width);
                }
            }
        }

        {
            if (giFrame.empty()) return false;

            out_genshin_screen.rect_client = cv::Rect(giRect.left, giRect.top, giRectClient.right - giRectClient.left, giRectClient.bottom - giRectClient.top);

            if (giFrame.depth() == CV_32F)
            {
                // HDR 路径：小地图首次成功检测后白点亮度即锁定，不再重复计算
                if (!out_genshin_screen.hdr_cache.white_point_locked)
                {
                    out_genshin_screen.hdr_cache.white_point = detect_white_point(giFrame);
                }
            }
            else
            {
                // SDR 路径：alpha 剥离 + 亮度提升
                preprocess_raw_frame(giFrame);
            }
            init_screen_frames(out_genshin_screen);

            // ---- 截图后立即执行小地图定位（避免后续单独调用）----
            if (out_minimap)
            {
                out_genshin_screen.config.is_used_alpha =
                    (genshin_handle.config.frame_source->type != tianli::frame::frame_source::source_type::window_graphics &&
                     !genshin_handle.config.is_force_used_no_alpha);

                if (find_minimap(out_genshin_screen, *out_minimap))
                {   
                    s_minimap_is_found = true;
                    out_minimap->is_minimap_fresh = true;
                    out_genshin_screen.hdr_cache.white_point_locked = true;                    
                    if (out_genshin_screen.config.is_controller_mode && !out_minimap->is_hires_minimap)
                    {
                        const auto& s = out_genshin_screen.config.controller_ui_scale;
                        cv::resize(out_minimap->img_minimap, out_minimap->img_minimap, cv::Size(),
                            1.0 / s, 1.0 / s, cv::INTER_AREA);
                    }
                }
            }
        }
        return true;
    }

    void init_screen_frames(GenshinScreen& out_genshin_screen)
    {
        auto& giFrame = out_genshin_screen.img_screen;
        const bool is_hdr = (giFrame.depth() == CV_32F);
        const double white_point = is_hdr ? out_genshin_screen.hdr_cache.white_point : 0.0;

        // 根据宽高比裁剪帧（原神客户端左上角对齐）
        const cv::Size2i effective_size = get_effective_size(giFrame.cols, giFrame.rows);
        const int x_size = effective_size.width;
        const int y_size = effective_size.height;

        // 小地图标定可能性区域（在 tl_sdr 坐标系内，原点 (0,0)）
        out_genshin_screen.rects.icon_sight_maybe = cv::Rect(
            static_cast<int>(x_size * 0.10), 0,
            static_cast<int>(x_size * 0.12), static_cast<int>(y_size * 0.10));

        // UID 区域（giFrame 坐标系）
        int UID_Rect_x = cvCeil(x_size - x_size * (1.0 - 0.865));
        int UID_Rect_y = cvCeil(y_size - 1080.0 * (1.0 - 0.9755));
        int UID_Rect_w = cvCeil(1920 * 0.11);
        int UID_Rect_h = cvCeil(1920 * 0.0938 * 0.11);
        out_genshin_screen.rects.uid = cv::Rect(UID_Rect_x, UID_Rect_y, UID_Rect_w, UID_Rect_h);
        out_genshin_screen.rects.uid += cv::Size2i{ (giFrame.cols - x_size), (giFrame.rows - y_size) };

        // ---- 一次 tone map，两块 8UC4 clone（后续 UI 检测全从 SDR 读，零 HDR 判断）----
        const cv::Rect tl_roi(0, 0, x_size / 4, y_size / 4);
        if (is_hdr)
        {
            out_genshin_screen.imgs.minimap_maybe = tone_map_hdr_to_sdr(giFrame(tl_roi).clone(), white_point);
            out_genshin_screen.imgs.uid_maybe = tone_map_hdr_to_sdr(giFrame(out_genshin_screen.rects.uid).clone(), white_point);
        }
        else
        {
            out_genshin_screen.imgs.minimap_maybe = giFrame(tl_roi).clone();
            out_genshin_screen.imgs.uid_maybe = giFrame(out_genshin_screen.rects.uid).clone();
        }
    }

    void preprocess_raw_frame(cv::Mat& mat)
    {
        // 仅处理非 HDR 路径（8U 输入）
        bool is_grayscale = (mat.channels() == 1);
        bool has_alpha = (mat.channels() == 4);

        cv::Mat bgr_mat;
        cv::Mat alpha_mat;
        std::vector<cv::Mat> bgr_a_channels;
        if (has_alpha)
        {
            bgr_mat = cv::Mat(mat.size(), CV_8UC3);
            alpha_mat = cv::Mat(mat.size(), CV_8UC1);
            bgr_a_channels = std::vector{ bgr_mat, alpha_mat };
            cv::mixChannels(mat, bgr_a_channels, { 0,0,1,1,2,2,3,3 });
        }
        else {
            bgr_mat = mat;
        }

        double min_col, max_col;
        cv::Mat grayscale_mat;
        if (!is_grayscale) {
            cv::cvtColor(bgr_mat, grayscale_mat, cv::COLOR_RGB2GRAY);
        }

        cv::minMaxLoc(grayscale_mat, &min_col, &max_col);
        if (max_col > 250)
        {
            return;
        }
        cv::Mat f_mat;
        bgr_mat.convertTo(f_mat, CV_32FC3);
        f_mat = f_mat * (255.0 / max_col);
        f_mat.convertTo(bgr_mat, CV_8UC3);

        if (has_alpha)
        {
            cv::mixChannels(bgr_a_channels, mat, { 0,0,1,1,2,2,3,3 });
        }
        else {
            mat = bgr_mat;
        }
    }
}
