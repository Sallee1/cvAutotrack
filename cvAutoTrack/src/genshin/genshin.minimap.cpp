#include "pch.h"
#include "genshin.minimap.h"
#include "genshin.screen.h"
#include "resources/Resources.h"

namespace TianLi::Genshin {
	class MinimapFounder {
		/**
		 * @brief 检查当前的匹配
		 * @param rect 待输出的举行
		 * @param distance 匹配距离
		 * @param genshin_icon_sight icon_sight对象
		 * @param is_ctrl_mode 是否是控制器模式
		 * @return 是否通过测试
		 */
		bool check_match(const cv::Rect& rect, double distance, const GenshinIconSight& genshin_icon_sight, bool& is_handle) {
			if (rect.width < genshin_icon_sight.config.min_size || rect.height < genshin_icon_sight.config.min_size)
			{
				return false;   //roi太小
			}
			if (rect.width > genshin_icon_sight.config.max_size || rect.height > genshin_icon_sight.config.max_size)
			{
				return false;   //roi太大
			}
			if (distance > genshin_icon_sight.config.min_distance)
			{
				return false;   //匹配率不足
			}
			double ratio = (double)rect.width / (double)rect.height;
			if (ratio < 1.0) ratio = 1.0 / ratio;
			if (ratio > genshin_icon_sight.config.ratio || ratio < 1.0 / genshin_icon_sight.config.ratio)
			{
				return false;   //宽高比不符合
			}

			// 测试成功，判断是键鼠还是手柄
			if (rect.width < genshin_icon_sight.config.ctrl_size)
			{
				is_handle = true;
			}
			else
			{
				is_handle = false;
			}

			return true;
		}

		/**
		 * @brief 待匹配的形状
		 * @param shape_src 输入形状轮廓坐标
		 * @param dst_img 待测试的图像
		 * @param threshold 测试图像阈值
		 * @param out_rect 待匹配形状的输出外框
		 * @param out_distance
		 * @return 是否查找成功
		 */
		bool shape_match(cv::Mat shape_src, cv::Mat icon_sight_maybe, double threshold, std::vector<GenshinIconSight>& genshin_icon_sights)
		{
			cv::cvtColor(icon_sight_maybe, icon_sight_maybe, cv::COLOR_BGR2GRAY);
			double min_val, max_val;
			cv::minMaxLoc(icon_sight_maybe, &min_val, &max_val);
			icon_sight_maybe = icon_sight_maybe > static_cast<int>(max_val * threshold);
			cv::Mat icon_sight_maybe_inv = 255 - icon_sight_maybe;

			//查找轮廓
			std::vector<cv::Mat> contours_icon_sight_maybe;
			cv::findContours(icon_sight_maybe, contours_icon_sight_maybe,
				cv::RetrievalModes::RETR_LIST, cv::ContourApproximationModes::CHAIN_APPROX_NONE);
			std::vector<cv::Mat> contours_icon_sight_maybe_inv;
			cv::findContours(icon_sight_maybe_inv, contours_icon_sight_maybe_inv,
				cv::RetrievalModes::RETR_LIST, cv::ContourApproximationModes::CHAIN_APPROX_NONE);
			contours_icon_sight_maybe.insert(contours_icon_sight_maybe.end(), contours_icon_sight_maybe_inv.begin(),
				contours_icon_sight_maybe_inv.end());

			//粗形状匹配
			double min_distance = 0.005;
			for (int i = 0; i < contours_icon_sight_maybe.size(); i++)
			{
				GenshinIconSight genshin_icon_sight;
#ifdef _CVAT_DEBUG
				cv::Mat debug_draw_contour_icon_sight_maybe = cv::Mat::zeros(icon_sight_maybe.size(), CV_8UC1);
				cv::drawContours(debug_draw_contour_icon_sight_maybe, contours_icon_sight_maybe, i, cv::Scalar(255), 1);
#endif
				double distance = cv::matchShapes(shape_src, contours_icon_sight_maybe[i], cv::CONTOURS_MATCH_I1, 0);
				if (distance < min_distance)
				{
					bool is_ctrl_mode_maybe = false;
					cv::Rect rect = cv::boundingRect(contours_icon_sight_maybe[i]);
					if (!check_match(rect, distance, genshin_icon_sight, is_ctrl_mode_maybe))
					{
						continue;
					}
					genshin_icon_sight.is_visial = true;
					genshin_icon_sight.is_ctrl_mode = is_ctrl_mode_maybe;
					genshin_icon_sight.rect_Icon_sight = cv::boundingRect(contours_icon_sight_maybe[i]);
					genshin_icon_sights.push_back(genshin_icon_sight);
				}
			}

			if (genshin_icon_sights.empty())
			{
				return false;
			}
			return true;
		}

		bool match_icon_sight(const GenshinScreen& genshin_screen, cv::Size2i minimap_size, float tpl_threshold, GenshinIconSight& out_genshin_icon_sight)
		{
			static cv::Mat& icon_sight_tpl = Resources::getInstance().IconSightTemplate;
			static std::vector<cv::Mat> contours_icon_sight_tpl;
			static bool is_first = true;

			// 从资源预处理模板
			if (is_first)
			{
				// 缩放键鼠和手柄模式的模板
				icon_sight_tpl = icon_sight_tpl > static_cast<int>(0.8 * 255.0);

				//查找轮廓
				cv::findContours(icon_sight_tpl, contours_icon_sight_tpl,
					cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
#ifdef _CVAT_DEBUG
				cv::Mat debug_draw_contour_icon_sight = cv::Mat::zeros(icon_sight_tpl.size(), CV_8UC1);
				cv::drawContours(debug_draw_contour_icon_sight, contours_icon_sight_tpl, 0, cv::Scalar(255), 1);
#endif
				is_first = false;
			}

			cv::Mat icon_sight_maybe = genshin_screen.imgs.minimap_maybe(genshin_screen.rects.icon_sight_maybe);
			
			std::vector<GenshinIconSight> matched_icon_sights;
			//暗形状匹配（大部分情况）
			if (shape_match(contours_icon_sight_tpl[0], icon_sight_maybe,
				out_genshin_icon_sight.config.icon_sight_threshold_low,
				matched_icon_sights))
			{
				//2025-12-28 追加模板匹配，筛选更符合的结果
				for(auto& icon_sight:matched_icon_sights)
				{
					if (match_quest(genshin_screen, icon_sight, minimap_size,tpl_threshold))
					{
						out_genshin_icon_sight = icon_sight;
						return true;
					}
				}
			}
			//亮形状匹配
			if (shape_match(contours_icon_sight_tpl[0], icon_sight_maybe, out_genshin_icon_sight.config.icon_sight_threshold_high, matched_icon_sights))
			{
				//2025-12-28 追加模板匹配，筛选更符合的结果
				for (auto& icon_sight : matched_icon_sights)
				{
					if (match_quest(genshin_screen, icon_sight, minimap_size, tpl_threshold))
					{
						out_genshin_icon_sight = icon_sight;
						return true;
					}
				}
			}
			return false;
		}

		bool match_quest(const GenshinScreen& genshin_screen, const GenshinIconSight& genshin_icon_sight, cv::Size2i minimap_size, float tpl_threshold)
		{
			//准备模板
			static bool is_first = true;
			static cv::Mat img_icon_quest_tpl;
			static cv::Mat f_img_icon_quest_tpl;
			static cv::Mat mask_icon_quest_tpl;
			static cv::Mat img_icon_quest_tpl_ctrl;
			static cv::Mat f_img_icon_quest_tpl_ctrl;
			static cv::Mat mask_icon_quest_tpl_ctrl;
			if (is_first)
			{
				cv::Mat& raw_icon_quest_tpl = Resources::getInstance().IconQuestTemplate;
				cv::resize(raw_icon_quest_tpl, img_icon_quest_tpl, { genshin_screen.config.icon_size,genshin_screen.config.icon_size }, 0.0, 0.0, cv::INTER_AREA);
				cv::resize(raw_icon_quest_tpl, img_icon_quest_tpl_ctrl, { genshin_screen.config.icon_size_ctrl,genshin_screen.config.icon_size_ctrl }, 0.0, 0.0, cv::INTER_AREA);
				mask_icon_quest_tpl = img_icon_quest_tpl > 250;
				mask_icon_quest_tpl_ctrl = img_icon_quest_tpl_ctrl > 250;
				img_icon_quest_tpl.convertTo(f_img_icon_quest_tpl, CV_32FC1, (1.0 / 255.0));
				img_icon_quest_tpl_ctrl.convertTo(f_img_icon_quest_tpl_ctrl, CV_32FC1, (1.0 / 255.0));
				is_first = false;
			}

			//定位旗子的位置，辅助判断是否是小地图界面
			cv::Rect rect_Icon_sight_screen = genshin_icon_sight.rect_Icon_sight + genshin_screen.rects.icon_sight_maybe.tl();
			cv::Rect rect_Icon_quest_maybe;
			if (genshin_icon_sight.is_ctrl_mode)
			{
				rect_Icon_quest_maybe = cv::Rect(
					cv::Point2i{
						rect_Icon_sight_screen.x + rect_Icon_sight_screen.width / 2 - static_cast<int>(minimap_size.width * genshin_screen.config.controller_ui_scale + 26.5) ,
						rect_Icon_sight_screen.y + static_cast<int>(minimap_size.height * genshin_screen.config.controller_ui_scale - 53)
					},
					cv::Size2i{
						53,53
					}
				);
			}
			else
			{
				rect_Icon_quest_maybe = cv::Rect(
					cv::Point2i{
						rect_Icon_sight_screen.x + rect_Icon_sight_screen.width / 2 - minimap_size.width - 32 ,
						rect_Icon_sight_screen.y + minimap_size.height - 64
					},
					cv::Size2i{
						64,64
					}
				);
			}

		if (rect_Icon_quest_maybe.x < 0 || rect_Icon_quest_maybe.y < 0
			|| rect_Icon_quest_maybe.x + rect_Icon_quest_maybe.width > genshin_screen.imgs.minimap_maybe.cols
			|| rect_Icon_quest_maybe.y + rect_Icon_quest_maybe.height > genshin_screen.imgs.minimap_maybe.rows)
			{
				//假阳性结果可能会导致越界
				return false;
			}

		cv::Mat img_icon_quest_maybe = genshin_screen.imgs.minimap_maybe(rect_Icon_quest_maybe);
			//cv::imshow("debug_icon_quest_maybe", img_icon_quest_maybe);
			//cv::waitKey(1);

			//简单做一个亮度规格化，然后执行模板匹配
			cv::cvtColor(img_icon_quest_maybe, img_icon_quest_maybe, cv::COLOR_RGB2GRAY);

			cv::Mat f_img_icon_quest_maybe;
			img_icon_quest_maybe.convertTo(f_img_icon_quest_maybe, CV_32FC1);

			double min_val, max_val;
			cv::minMaxLoc(f_img_icon_quest_maybe, &min_val, &max_val);
			f_img_icon_quest_maybe = f_img_icon_quest_maybe / max_val;
			f_img_icon_quest_maybe.convertTo(img_icon_quest_maybe, CV_8U, 255.0);

			if (max_val < 230)
			{
				//应该没有玩家用这么低的亮度玩原吧...算匹配失败
				//不然纯色底不好处理
				return false;
			}

			//模板匹配
			cv::Mat match_result;
			cv::Mat* tpl_img = &img_icon_quest_tpl;
			cv::Mat* tpl_mask = &mask_icon_quest_tpl;
			cv::Mat* f_tpl_img = &f_img_icon_quest_tpl;

			if (genshin_icon_sight.is_ctrl_mode)
			{
				tpl_img = &img_icon_quest_tpl_ctrl;
				tpl_mask = &mask_icon_quest_tpl_ctrl;
				f_tpl_img = &f_img_icon_quest_tpl_ctrl;
			}
			cv::matchTemplate(img_icon_quest_maybe, *tpl_img, match_result, cv::TM_SQDIFF, *tpl_mask);

			//根据模板粗匹配结果，计算平均差值
			cv::minMaxLoc(img_icon_quest_maybe, &min_val, &max_val);
			cv::Point2i min_loc, max_loc;
			cv::minMaxLoc(match_result, &min_val, &max_val, &min_loc, &max_loc);
			cv::Mat diff;
			cv::subtract(f_img_icon_quest_maybe(cv::Rect{ min_loc ,f_tpl_img->size() }), *f_tpl_img, diff);
			diff = cv::abs(diff);

			double mean = cv::mean(diff, *tpl_mask)[0];

			if (mean > tpl_threshold)
			{
				return false;
			}
			return true;
		}

		/**
		 * @brief 填充地图
		 * @param minimap 小地图图形
		 * @param out_minimap 输出地图图形
		 * @param inner_size 收缩尺寸
		 * @param padding_size 填充尺寸
		 * @return
		 */
		bool paddingminimap(const cv::Mat& minimap, cv::Mat& out_minimap, int inner_size, int padding_size)
		{
			//1. 小地图使用圆形填充
			out_minimap = minimap.clone();
			cv::Mat mask_circle = cv::Mat::ones(out_minimap.size(), CV_8UC1);
			cv::circle(mask_circle, out_minimap.size() / 2, out_minimap.rows / 2 - inner_size,
				cv::Scalar(0, 0, 0, 0), cv::FILLED, cv::LineTypes::LINE_AA);

			out_minimap.setTo(cv::Scalar(0, 0, 0), mask_circle);

			cv::copyMakeBorder(out_minimap, out_minimap, padding_size, padding_size, padding_size, padding_size, cv::BORDER_CONSTANT);
			return true;
		}

	public:
		bool cailb_minimap_impl(const GenshinScreen& genshin_screen, GenshinMinimap& out_genshin_minimap)
		{
			// rect: 当 is_search_mode==false 时使用已标定的 minimap 矩形（目前 is_search_mode 始终为 true）
			cv::Rect minimap_rect;
			bool is_ctrl_mode = false;
			if (genshin_screen.config.is_search_mode)
			{
				GenshinIconSight genshin_icon_sight;
				if (match_icon_sight(genshin_screen, out_genshin_minimap.config.minimap_size, genshin_icon_sight.config.tplmatch_max_diff,genshin_icon_sight))
				{
					if (genshin_icon_sight.is_ctrl_mode)
					{
						genshin_icon_sight.rect_Icon_sight = cv::Rect{
							cv::Point2i{genshin_icon_sight.rect_Icon_sight.x + genshin_icon_sight.rect_Icon_sight.width / 2 - genshin_screen.config.icon_size_ctrl / 2,
							genshin_icon_sight.rect_Icon_sight.y + genshin_icon_sight.rect_Icon_sight.height / 2 - genshin_screen.config.icon_size_ctrl / 2},
						cv::Size2i{genshin_screen.config.icon_size_ctrl, genshin_screen.config.icon_size_ctrl} };
					}
					else
					{
						genshin_icon_sight.rect_Icon_sight = cv::Rect{
						genshin_icon_sight.rect_Icon_sight.x + genshin_icon_sight.rect_Icon_sight.width / 2 - genshin_screen.config.icon_size / 2,
						genshin_icon_sight.rect_Icon_sight.y + genshin_icon_sight.rect_Icon_sight.height / 2 - genshin_screen.config.icon_size / 2,
						genshin_screen.config.icon_size, genshin_screen.config.icon_size };
					}
					genshin_icon_sight.rect_Icon_sight &= cv::Rect{ 0,0,genshin_screen.imgs.minimap_maybe.cols, genshin_screen.imgs.minimap_maybe.rows };
#ifdef _CVAT_DEBUG
                    cv::Mat debug_icon_sight_maybe = genshin_screen.imgs.minimap_maybe(genshin_screen.rects.icon_sight_maybe);
					cv::Mat debug_icon_sight_found = debug_icon_sight_maybe(genshin_icon_sight.rect_Icon_sight);
#endif
				}

				if (!genshin_icon_sight.is_visial)
				{
					return false;
				}
				is_ctrl_mode = genshin_icon_sight.is_ctrl_mode;
				//2025-12-28: 旗子检查移动到了匹配图标步骤上，以排除假阳性结果
				//旗子检查通过，有小地图，则给小地图相关参数赋值
				cv::Rect rect_Icon_sight_screen = genshin_icon_sight.rect_Icon_sight + genshin_screen.rects.icon_sight_maybe.tl();
				cv::Rect minimap_rect_maybe;
				if (genshin_icon_sight.is_ctrl_mode)
				{
					minimap_rect_maybe.x = rect_Icon_sight_screen.x + rect_Icon_sight_screen.width / 2 - static_cast<int>(out_genshin_minimap.config.minimap_size.width * genshin_screen.config.controller_ui_scale);
					minimap_rect_maybe.y = rect_Icon_sight_screen.y;
					minimap_rect_maybe.width = static_cast<int>(out_genshin_minimap.config.minimap_size.width * genshin_screen.config.controller_ui_scale);
					minimap_rect_maybe.height = static_cast<int>(out_genshin_minimap.config.minimap_size.height * genshin_screen.config.controller_ui_scale);
				}
				else
				{
					minimap_rect_maybe.x = rect_Icon_sight_screen.x + rect_Icon_sight_screen.width / 2 - static_cast<int>(out_genshin_minimap.config.minimap_size.width);
					minimap_rect_maybe.y = rect_Icon_sight_screen.y;
					minimap_rect_maybe.width = static_cast<int>(out_genshin_minimap.config.minimap_size.width);
					minimap_rect_maybe.height = static_cast<int>(out_genshin_minimap.config.minimap_size.height);
				}

				if(minimap_rect_maybe.x < 0 || minimap_rect_maybe.y < 0 ||
					minimap_rect_maybe.x + minimap_rect_maybe.width > genshin_screen.imgs.minimap_maybe.cols ||
					minimap_rect_maybe.y + minimap_rect_maybe.height > genshin_screen.imgs.minimap_maybe.rows)
				{
					return false;
				}

				minimap_rect = minimap_rect_maybe;
			}
			// center point
			auto minimap_center = cv::Point(minimap_rect.x + (minimap_rect.width) / 2, minimap_rect.y + (minimap_rect.height) / 2);

			// 手柄模式：若缓存了高分辨率区域（有效分辨率大于缩放后分辨率的120%），
			// 该区域已预缩放为缩放后区域的120%，直接截取即为标准键鼠尺寸
			bool is_hires_used = false;
			if (is_ctrl_mode && !genshin_screen.imgs.minimap_maybe_hires.empty())
			{
				const cv::Mat& hires_maybe = genshin_screen.imgs.minimap_maybe_hires;
				const float hires_scale = genshin_screen.imgs.minimap_maybe_hires_scale;

				cv::Rect hires_rect(
					cvRound(minimap_rect.x * hires_scale),
					cvRound(minimap_rect.y * hires_scale),
					cvRound(minimap_rect.width * hires_scale),
					cvRound(minimap_rect.height * hires_scale));
				hires_rect &= cv::Rect(0, 0, hires_maybe.cols, hires_maybe.rows);

				if (hires_rect.width > 0 && hires_rect.height > 0)
				{
					// 缓存区域已按标准比例（120%）预缩放，直接截取即为标准键鼠尺寸，无需再次缩放
					cv::Mat img_hires = hires_maybe(hires_rect).clone();
					if (img_hires.depth() == CV_32F)
					{
						// HDR 路径：与缩放后区域使用同一白点做 tone map
						img_hires = tone_map_hdr_to_sdr(img_hires, genshin_screen.hdr_cache.white_point);
					}
					out_genshin_minimap.img_minimap = img_hires;
					is_hires_used = true;
				}
			}
			if (!is_hires_used)
			{
				out_genshin_minimap.img_minimap = genshin_screen.imgs.minimap_maybe(minimap_rect).clone();
			}
			out_genshin_minimap.is_hires_minimap = is_hires_used;

			out_genshin_minimap.minimap_diameter = std::min(out_genshin_minimap.img_minimap.rows, out_genshin_minimap.img_minimap.cols) * 0.95f;
			paddingminimap(out_genshin_minimap.img_minimap, out_genshin_minimap.img_minimap_padding, static_cast<int>(out_genshin_minimap.img_minimap.rows * 0.05f), 32);

			out_genshin_minimap.rect_minimap = minimap_rect;
			out_genshin_minimap.point_minimap_center = minimap_center;

			// 以实际输出的小地图尺寸计算内部区域（高分辨率手柄模式下输出为标准键鼠尺寸）
			const int minimap_width = out_genshin_minimap.img_minimap.cols;
			const int minimap_height = out_genshin_minimap.img_minimap.rows;

			int Avatar_Rect_x = cvRound(minimap_width * 0.4);
			int Avatar_Rect_y = cvRound(minimap_height * 0.4);
			int Avatar_Rect_w = cvRound(minimap_width * 0.2);
			int Avatar_Rect_h = cvRound(minimap_height * 0.2);

			out_genshin_minimap.rect_avatar = cv::Rect(Avatar_Rect_x, Avatar_Rect_y, Avatar_Rect_w, Avatar_Rect_h);
			out_genshin_minimap.img_avatar = out_genshin_minimap.img_minimap(out_genshin_minimap.rect_avatar);

			int Viewer_Rect_x = cvRound(minimap_width * 0.2);
			int Viewer_Rect_y = cvRound(minimap_height * 0.2);
			int Viewer_Rect_w = cvRound(minimap_width * 0.6);
			int Viewer_Rect_h = cvRound(minimap_height * 0.6);

			out_genshin_minimap.rect_viewer = cv::Rect(Viewer_Rect_x, Viewer_Rect_y, Viewer_Rect_w, Viewer_Rect_h);
			out_genshin_minimap.img_viewer = out_genshin_minimap.img_minimap(out_genshin_minimap.rect_viewer);

			return true;
		}
	};

	bool find_minimap(const GenshinScreen& genshin_screen, GenshinMinimap& out_genshin_minimap)
	{
		static MinimapFounder founder;
		return founder.cailb_minimap_impl(genshin_screen, out_genshin_minimap);
	}
}
