#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <opencv2/core.hpp>

namespace fs = std::filesystem;

namespace TianLi::CacheCodec
{
	/// 单文件压缩缓存（.zstd）的内存表示。
	/// 与 MapKeypointCache 字段一一对应，单独定义是为了让编解码器不依赖
	/// KeypointsCache/Resources/Matcher 等上层模块，便于独立测试。
	struct CompactCacheData
	{
		std::string build_time;
		std::string build_version;
		std::string build_version_end;

		std::vector<cv::KeyPoint> keypoints;
		cv::Mat descriptors;   // CV_8U 连续矩阵，rows == keypoints.size()

		cv::Size2i map_size{};
		cv::Point2i map_origin{};
		cv::Size2i lsh_cell{};
		cv::Size2i lsh_grid_dims{};
		std::vector<int> lsh_cell_offsets;
		std::vector<int> lsh_kp_indices;

		std::vector<cv::Rect2i> block_rects;
		std::vector<int> block_offsets;
	};

	inline constexpr uint32_t kFormatVersion = 1;
	inline constexpr char kMagic[8] = { 'C', 'V', 'A', 'T', 'Z', 'S', 'T', 'D' };

	/// 将 MapKeypointCache 等价数据 + 原始 faiss 索引字节写成单文件压缩缓存。
	/// faiss_bytes 必须是 faiss::write_index_binary 产出的 IBHf 格式，
	/// 且其 xb 必须与 data.descriptors 逐字节一致。
	bool save(const fs::path& file, const CompactCacheData& data, const std::vector<uint8_t>& faiss_bytes);

	/// 读取单文件压缩缓存。
	/// @param version_only 为 true 时只解析元数据（build_version 等），不展开大块数据，
	///                     faiss_bytes 不被填充；用于加载前的版本校验。
	/// 成功时 out_data 与 faiss_bytes 完整可用。
	bool load(const fs::path& file, CompactCacheData& out_data, std::vector<uint8_t>& faiss_bytes,
	          bool version_only = false);
}
