#include "HnswPruner.h"

#include <faiss/impl/HNSW.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace TianLi::Match::HnswPrune {

	namespace {
		// level-0 容量由 2*M 决定；生产 M=32 时为 64。留出足够余量，
		// 超过它的异常图节点直接跳过，避免在 OpenMP 区域内分配内存。
		constexpr size_t kMaxCandidates = 256;

		struct Candidate
		{
			int32_t id = -1;
			int32_t dist = 0;
		};

		// 本地 Hamming 实现：用 memcpy 读 64-bit word，避免对齐假设；
		// 同时支持非 8 字节整数倍的 code_size。
		inline int hamming_code(const uint8_t* a, const uint8_t* b,
		                        size_t code_size)
		{
			int sum = 0;
			size_t i = 0;
			for (; i + 8 <= code_size; i += 8)
			{
				uint64_t x = 0, y = 0;
				std::memcpy(&x, a + i, sizeof(x));
				std::memcpy(&y, b + i, sizeof(y));
				sum += static_cast<int>(std::popcount(x ^ y));
			}
			for (; i < code_size; ++i)
				sum += static_cast<int>(std::popcount(
					static_cast<unsigned>(a[i] ^ b[i])));
			return sum;
		}
	}

	Stats prune_level0(faiss::HNSW& hnsw, const uint8_t* codes,
	                   size_t code_size, float alpha)
	{
		Stats stats;
		stats.ntotal = hnsw.levels.size();

		// alpha<=0 表示关闭；NaN/inf 也不处理。
		if (!codes || code_size == 0 || stats.ntotal == 0)
			return stats;
		if (!(alpha > 0.0f) || !std::isfinite(alpha))
			return stats;

		auto& nb_vec = hnsw.neighbors;
		if (!nb_vec.is_owned || nb_vec.data() == nullptr ||
		    nb_vec.size() == 0)
			return stats;
		if (hnsw.offsets.size() != stats.ntotal + 1 ||
		    hnsw.cum_nneighbor_per_level.size() < 2 ||
		    hnsw.offsets.back() > nb_vec.size())
			return stats;

		int32_t* neighbors = nb_vec.data();

		long long before = 0;
		long long after = 0;
		long long touched = 0;
		long long skipped = 0;

#pragma omp parallel for schedule(dynamic, 256) reduction(+ : before, after, touched, skipped)
		for (faiss::idx_t i = 0; i < static_cast<faiss::idx_t>(stats.ntotal); ++i)
		{
			size_t begin = 0, end = 0;
			hnsw.neighbor_range(i, 0, &begin, &end);
			const size_t cap = end - begin;
			if (cap > kMaxCandidates)
			{
				++skipped;
				continue;
			}
			++touched;

			const uint8_t* code_i = codes + static_cast<size_t>(i) * code_size;

			// faiss 的邻居列表以 -1 结尾；有效项一定在段首。
			std::array<Candidate, kMaxCandidates> cand;
			size_t n = 0;
			for (size_t j = begin; j < end; ++j)
			{
				const int32_t v = neighbors[j];
				if (v < 0)
					break;
				if (v == i || static_cast<size_t>(v) >= stats.ntotal)
					continue;

				// 同一节点内去重，避免重复 id 在距离为 0 时都被保留。
				bool duplicate = false;
				for (size_t k = 0; k < n; ++k)
				{
					if (cand[k].id == v)
					{
						duplicate = true;
						break;
					}
				}
				if (duplicate)
					continue;

				cand[n].id = v;
				cand[n].dist = hamming_code(
					code_i, codes + static_cast<size_t>(v) * code_size,
					code_size);
				++n;
				++before;
			}
			if (n == 0)
				continue;

			// 与研究口径一致：按 (距离, id) 全序排序，保证结果确定。
			std::sort(cand.begin(), cand.begin() + n,
				[](const Candidate& a, const Candidate& b)
				{
					if (a.dist != b.dist)
						return a.dist < b.dist;
					return a.id < b.id;
				});

			std::array<int32_t, kMaxCandidates> kept;
			size_t kept_count = 0;
			for (size_t c = 0; c < n; ++c)
			{
				const uint8_t* code_v =
					codes + static_cast<size_t>(cand[c].id) * code_size;
				bool dominated = false;
				for (size_t k = 0; k < kept_count; ++k)
				{
					const int d_kv = hamming_code(
						codes + static_cast<size_t>(kept[k]) * code_size,
						code_v, code_size);
					if (alpha * static_cast<float>(d_kv) <
					    static_cast<float>(cand[c].dist))
					{
						dominated = true;
						break;
					}
				}
				if (!dominated)
					kept[kept_count++] = cand[c].id;
			}

			for (size_t k = 0; k < kept_count; ++k)
				neighbors[begin + k] = kept[k];
			for (size_t k = kept_count; k < cap; ++k)
				neighbors[begin + k] = -1;
			after += static_cast<long long>(kept_count);
		}

		stats.level0_before = static_cast<size_t>(before);
		stats.level0_after = static_cast<size_t>(after);
		stats.nodes_touched = static_cast<size_t>(touched);
		stats.nodes_skipped = static_cast<size_t>(skipped);
		return stats;
	}

} // namespace TianLi::Match::HnswPrune
