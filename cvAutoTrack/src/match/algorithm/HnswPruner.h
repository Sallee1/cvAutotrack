#pragma once

#include <cstddef>
#include <cstdint>

namespace faiss {
	struct HNSW;
}

namespace TianLi::Match::HnswPrune {

	/// 一次 level-0 剪枝的统计信息。
	struct Stats
	{
		size_t ntotal = 0;          ///< 索引节点数
		size_t level0_before = 0;   ///< 剪枝前 level-0 有效边数
		size_t level0_after = 0;    ///< 剪枝后 level-0 有效边数
		size_t nodes_touched = 0;   ///< 实际处理的节点数
		size_t nodes_skipped = 0;   ///< 因容量异常等原因跳过的节点数
	};

	/// 对 IndexBinaryHNSW 的 level 0 做一次后置 RNG（相对邻域图）剪枝。
	///
	/// @param hnsw       要修改的 HNSW 图；只改写 level 0 的 neighbors 槽位。
	/// @param codes      按节点 id 连续存放的二值描述子（code_size 字节/节点）。
	/// @param code_size  每个描述子的字节数，即 d / 8。
	/// @param alpha      剪枝强度：<=0 / 非有限值时不处理；1.0 为标准 RNG；
	///                   >1 保留更多边，<1 更激进。
	/// @return 统计信息。alpha<=0 或参数异常时返回未修改图的空统计。
	///
	/// 保留的邻居会被紧凑写到每个节点 level-0 段的段首，剩余槽位填 -1。
	/// faiss 搜索和 CacheCodec 都依赖“有效项在前、-1 在后”的布局。
	Stats prune_level0(faiss::HNSW& hnsw,
	                   const uint8_t* codes,
	                   size_t code_size,
	                   float alpha);

} // namespace TianLi::Match::HnswPrune
