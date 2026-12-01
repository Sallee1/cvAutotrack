// HNSW level-0 剪枝器独立验证：
//   1. 构建带近重复簇的二进制 HNSW
//   2. alpha=0 不改变索引；alpha=1.0 只缩减 level 0，上层不变
//   3. 每个 level-0 段保持“有效 id 在前、-1 在后”
//   4. faiss IBHf 写出/读回后图结构与搜索结果一致

#include "match/algorithm/HnswPruner.h"

#include <faiss/IndexBinaryHNSW.h>
#include <faiss/impl/HNSW.h>
#include <faiss/index_io.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace
{
	namespace HnswPrune = TianLi::Match::HnswPrune;
	namespace fs = std::filesystem;

	int g_failures = 0;

	void fail(const std::string& what)
	{
		std::cerr << "FAIL: " << what << "\n";
		++g_failures;
	}

#define CHECK(cond) \
	do { \
		if (!(cond)) fail(std::string(#cond) + " (line " + std::to_string(__LINE__) + ")"); \
	} while (0)

	size_t count_layer(const faiss::HNSW& h, int layer)
	{
		size_t total = 0;
		const size_t n = h.levels.size();
		for (size_t i = 0; i < n; ++i)
		{
			if (layer >= h.levels[i]) continue;
			size_t begin = 0, end = 0;
			h.neighbor_range(static_cast<faiss::idx_t>(i), layer, &begin, &end);
			for (size_t j = begin; j < end; ++j)
			{
				if (h.neighbors[j] < 0) break;
				++total;
			}
		}
		return total;
	}

	size_t count_upper(const faiss::HNSW& h)
	{
		size_t total = 0;
		for (int l = 1; l <= h.max_level; ++l)
			total += count_layer(h, l);
		return total;
	}

	bool validate_level0(const faiss::HNSW& h, size_t ntotal)
	{
		std::vector<int32_t> mark(ntotal, -1);
		bool ok = true;
		for (size_t i = 0; i < ntotal; ++i)
		{
			size_t begin = 0, end = 0;
			h.neighbor_range(static_cast<faiss::idx_t>(i), 0, &begin, &end);
			bool hole = false;
			for (size_t j = begin; j < end; ++j)
			{
				const int32_t id = h.neighbors[j];
				if (id < 0)
				{
					hole = true;
					continue;
				}
				if (hole)
				{
					fail("node " + std::to_string(i) + ": valid id after -1");
					ok = false;
					break;
				}
				if (id >= static_cast<int32_t>(ntotal))
				{
					fail("node " + std::to_string(i) + ": id out of range");
					ok = false;
					break;
				}
				if (mark[id] == static_cast<int32_t>(i))
				{
					fail("node " + std::to_string(i) + ": duplicate id");
					ok = false;
					break;
				}
				mark[id] = static_cast<int32_t>(i);
			}
		}
		return ok;
	}

	std::vector<uint8_t> make_descriptors(size_t n, size_t code_size, uint32_t seed)
	{
		std::mt19937 rng(seed);
		std::vector<std::array<uint8_t, 32>> base(512);
		for (auto& b : base)
			for (auto& v : b) v = static_cast<uint8_t>(rng() & 0xff);

		std::vector<uint8_t> data(n * code_size, 0);
		for (size_t i = 0; i < n; ++i)
		{
			auto& row = base[i % base.size()];
			std::memcpy(data.data() + i * code_size, row.data(),
			            std::min(code_size, row.size()));
			// 大部分是近重复，少量保持完全相同，确保 RNG 剪枝有实际效果。
			const int flips = (i % 97 == 0) ? 0 : static_cast<int>(rng() % 9);
			for (int f = 0; f < flips; ++f)
			{
				const uint32_t bit = rng() % 256;
				data[i * code_size + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
			}
		}
		return data;
	}
}

namespace
{
	// 手工构造 4 节点、1 字节描述子的图，用来验证 alpha 方向与精确保留结果。
	// node0: level0 [1,2,3,-1]，level1 [1,2]；其余节点为空。
	// 距离：d01=1, d02=2, d03=2, d12=1, d13=3, d23=2。
	faiss::HNSW make_small_graph()
	{
		faiss::HNSW h(2);
		h.levels = { 2, 1, 1, 1 };
		h.offsets = { 0, 6, 10, 14, 18 };
		h.max_level = 1;
		h.entry_point = 0;
		h.neighbors.resize(18, -1);
		int32_t* nb = h.neighbors.data();
		nb[0] = 1; nb[1] = 2; nb[2] = 3;      // node0 level0
		nb[4] = 1; nb[5] = 2;                  // node0 level1
		return h;
	}

	void test_small_graph()
	{
		const std::array<uint8_t, 4> codes = { 0x00, 0x01, 0x03, 0x06 };

		struct Case { float alpha; std::array<int32_t, 4> l0; size_t after; };
		const Case cases[] = {
			{ 0.5f, { 1, -1, -1, -1 }, 1 },
			{ 1.0f, { 1,  3, -1, -1 }, 2 },
			{ 2.0f, { 1,  2,  3, -1 }, 3 },
		};
		for (const auto& c : cases)
		{
			auto h = make_small_graph();
			const auto st = HnswPrune::prune_level0(h, codes.data(), 1, c.alpha);
			CHECK(st.ntotal == 4);
			CHECK(st.level0_before == 3);
			CHECK(st.level0_after == c.after);
			CHECK(st.nodes_skipped == 0);
			for (size_t j = 0; j < c.l0.size(); ++j)
				CHECK(h.neighbors[j] == c.l0[j]);
			// 上层 [1,2] 必须保持不变。
			CHECK(h.neighbors[4] == 1);
			CHECK(h.neighbors[5] == 2);
		}

		// alpha=0 完整不动。
		auto h = make_small_graph();
		std::vector<int32_t> before(h.neighbors.data(),
		                            h.neighbors.data() + h.neighbors.size());
		const auto st = HnswPrune::prune_level0(h, codes.data(), 1, 0.0f);
		CHECK(st.level0_before == 0 && st.level0_after == 0);
		CHECK(std::memcmp(before.data(), h.neighbors.data(),
		                  before.size() * sizeof(int32_t)) == 0);
	}
}

int main()
{
	test_small_graph();

	const size_t n = 20000;
	const size_t code_size = 32;   // 256-bit
	const faiss::idx_t k = 5;
	const size_t nq = 200;

	auto data = make_descriptors(n, code_size, 20261130);

	faiss::IndexBinaryHNSW index(static_cast<int>(code_size * 8), 16);
	index.hnsw.efConstruction = 40;
	index.add(static_cast<faiss::idx_t>(n), data.data());
	index.hnsw.efSearch = 16;

	CHECK(index.ntotal == static_cast<faiss::idx_t>(n));
	if (index.ntotal != static_cast<faiss::idx_t>(n))
	{
		std::cerr << "index build failed\n";
		return 1;
	}

	const size_t before_level0 = count_layer(index.hnsw, 0);
	const size_t before_upper = count_upper(index.hnsw);
	std::cout << "before: n=" << n << " level0=" << before_level0
	          << " upper=" << before_upper << "\n";

	// alpha=0 必须完全不动图。
	std::vector<int32_t> snapshot(index.hnsw.neighbors.data(),
	                              index.hnsw.neighbors.data() + index.hnsw.neighbors.size());
	const auto stats0 = HnswPrune::prune_level0(index.hnsw, data.data(), code_size, 0.0f);
	CHECK(stats0.level0_before == 0 && stats0.level0_after == 0);
	CHECK(std::memcmp(snapshot.data(), index.hnsw.neighbors.data(),
	                  snapshot.size() * sizeof(int32_t)) == 0);

	// 标准 RNG 剪枝。
	const auto stats = HnswPrune::prune_level0(index.hnsw, data.data(), code_size, 1.0f);
	const size_t after_level0 = count_layer(index.hnsw, 0);
	const size_t after_upper = count_upper(index.hnsw);
	std::cout << "after:  level0=" << after_level0 << " upper=" << after_upper
	          << " (stats " << stats.level0_before << " -> " << stats.level0_after << ")\n";

	CHECK(stats.ntotal == n);
	CHECK(stats.level0_after == after_level0);
	CHECK(stats.level0_before <= before_level0);
	CHECK(stats.nodes_skipped == 0);
	CHECK(after_level0 < before_level0);
	CHECK(after_upper == before_upper);
	CHECK(validate_level0(index.hnsw, n));

	// 剪枝后搜索不能崩溃，label 必须在合法范围内。
	std::vector<int32_t> dist(nq * static_cast<size_t>(k), 0);
	std::vector<faiss::idx_t> labels(nq * static_cast<size_t>(k), -1);
	index.search(static_cast<faiss::idx_t>(nq), data.data(), k,
	             dist.data(), labels.data());
	for (size_t i = 0; i < nq; ++i)
	{
		for (size_t j = 0; j < static_cast<size_t>(k); ++j)
		{
			const faiss::idx_t id = labels[i * static_cast<size_t>(k) + j];
			CHECK(id >= -1);
			CHECK(id < static_cast<faiss::idx_t>(n));
			if (id >= 0)
				CHECK(dist[i * static_cast<size_t>(k) + j] >= 0);
		}
	}

	// IBHf 往返：图结构、搜索结果必须一致。
	const fs::path tmp = fs::temp_directory_path() / "cvautotrack_hnsw_prune_test.faiss";
	faiss::write_index_binary(&index, tmp.string().c_str());
	std::unique_ptr<faiss::IndexBinary> reloaded(faiss::read_index_binary(tmp.string().c_str()));
	CHECK(reloaded != nullptr);
	if (reloaded)
	{
		auto* rh = dynamic_cast<faiss::IndexBinaryHNSW*>(reloaded.get());
		CHECK(rh != nullptr);
		if (rh)
		{
			CHECK(rh->ntotal == static_cast<faiss::idx_t>(n));
			CHECK(rh->hnsw.levels.size() == n);
			CHECK(rh->hnsw.neighbors.size() == index.hnsw.neighbors.size());
			CHECK(count_layer(rh->hnsw, 0) == after_level0);
			CHECK(count_upper(rh->hnsw) == after_upper);
			CHECK(std::memcmp(rh->hnsw.neighbors.data(), index.hnsw.neighbors.data(),
			                  index.hnsw.neighbors.size() * sizeof(int32_t)) == 0);

			rh->hnsw.efSearch = 16;
			std::vector<int32_t> dist2(nq * static_cast<size_t>(k), 0);
			std::vector<faiss::idx_t> labels2(nq * static_cast<size_t>(k), -1);
			rh->search(static_cast<faiss::idx_t>(nq), data.data(), k,
			           dist2.data(), labels2.data());
			CHECK(std::memcmp(dist2.data(), dist.data(), dist.size() * sizeof(int32_t)) == 0);
			CHECK(std::memcmp(labels2.data(), labels.data(), labels.size() * sizeof(faiss::idx_t)) == 0);
		}
	}
	std::error_code ec;
	fs::remove(tmp, ec);

	std::cout << (g_failures == 0 ? "PASS" : "FAIL") << "\n";
	return g_failures == 0 ? 0 : 1;
}
