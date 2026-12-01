#include "pch.h"
#include "FaissIndexedMatcher.h"
#include "HnswPruner.h"
#include "utils/log/cvat_logger.h"
#include "utils/utils.userenv.h"

#include <faiss/IndexBinaryFlat.h>
#include <faiss/IndexBinaryIVF.h>
#include <faiss/IndexBinaryHNSW.h>
#include <faiss/IndexBinaryHash.h>
#include <faiss/index_io.h>
#include <faiss/impl/io.h>

#include <omp.h>
#include <cstring>
#include <exception>
#include <utility>
#include <vector>

// ===== FaissIndexedMatcher =====

namespace {
	/// 零拷贝内存读取器：避免 VectorIOReader 复制整份 240MB 索引字节
	struct MemoryIOReader : faiss::IOReader
	{
		const uint8_t* ptr = nullptr;
		size_t size = 0;
		size_t off = 0;

		size_t operator()(void* dst, size_t sz, size_t nitems) override
		{
			if (sz == 0) return 0;
			const size_t bytes = sz * nitems;
			const size_t remain = (off <= size) ? (size - off) : 0;
			const size_t take = bytes < remain ? bytes : remain;
			if (take) std::memcpy(dst, ptr + off, take);
			off += take;
			return take / sz;
		}
	};

	/// faiss 的 IndexBinaryHNSW::search 内部用 OpenMP 对查询做并行（默认全核）。
	/// 这里在单次搜索期间临时压低线程数，析构时恢复，避免影响进程内其它 OpenMP 使用者。
	class ScopedOmpThreadCap
	{
	public:
		explicit ScopedOmpThreadCap(int cap)
			: m_prev(omp_get_max_threads())
		{
			if (cap > 0 && cap < m_prev)
				omp_set_num_threads(cap);
		}

		~ScopedOmpThreadCap()
		{
			omp_set_num_threads(m_prev);
		}

		ScopedOmpThreadCap(const ScopedOmpThreadCap&) = delete;
		ScopedOmpThreadCap& operator=(const ScopedOmpThreadCap&) = delete;

	private:
		int m_prev;
	};
}

FaissIndexedMatcher::FaissIndexedMatcher(FactoryFunc factory, float hnsw_prune_alpha)
	: m_factory(std::move(factory))
	, m_max_search_threads(TianLi::Utils::UserEnv::get_default_search_thread_limit())
	, m_hnsw_prune_alpha(hnsw_prune_alpha)
{
}

FaissIndexedMatcher::~FaissIndexedMatcher()
{
}

static bool cache_hit(const std::unique_ptr<faiss::IndexBinary>& idx, const cv::Mat& cached, const cv::Mat& incoming)
{
	return (idx != nullptr)
		&& cached.data == incoming.data
		&& cached.rows == incoming.rows
		&& cached.cols == incoming.cols
		&& cached.type() == incoming.type();
}

void FaissIndexedMatcher::build(const cv::Mat& train_descriptors)
{
	if (train_descriptors.empty()) return;
	if (cache_hit(m_index, m_train_descriptors, train_descriptors)) return;

	m_index = nullptr;

	int d = train_descriptors.cols * 8; // bits
	int nb = train_descriptors.rows;
	const auto* data = reinterpret_cast<const uint8_t*>(train_descriptors.data);

	std::unique_ptr<faiss::IndexBinary> idx = std::move(m_factory(d, nb));
#ifdef _CVAT_DEBUG_LOG
    auto __begin_time = std::chrono::steady_clock::now();
#endif
	idx->train(nb, data);
	idx->add(nb, data);

	// HNSW level-0 后置 RNG 剪枝：只改 neighbors，不改 cum/offsets/levels。
	// 失败时保留当前图，不让一次优化阻断索引构建。
	if (m_hnsw_prune_alpha > 0.0f)
	{
		if (auto* hnsw_index = dynamic_cast<faiss::IndexBinaryHNSW*>(idx.get()))
		{
			if (d % 8 != 0 ||
			    hnsw_index->hnsw.levels.size() != static_cast<size_t>(nb))
			{
				LOGW("HNSW prune skipped: descriptor/index mismatch (d={}, ntotal={}, nb={})",
				     d, hnsw_index->hnsw.levels.size(), nb);
			}
			else
			{
				try
				{
					const auto prune_begin = std::chrono::steady_clock::now();
					const auto stats = TianLi::Match::HnswPrune::prune_level0(
						hnsw_index->hnsw, data, static_cast<size_t>(d) / 8,
						m_hnsw_prune_alpha);
					const auto prune_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
						std::chrono::steady_clock::now() - prune_begin).count();
					const double kept_pct = stats.level0_before == 0 ? 0.0
						: 100.0 * static_cast<double>(stats.level0_after) /
						  static_cast<double>(stats.level0_before);
					LOGI("HNSW level0 prune: alpha={:.2f}, edges {} -> {} ({:.1f}% kept), nodes={}, skipped={}, {} ms",
					     m_hnsw_prune_alpha, stats.level0_before, stats.level0_after,
					     kept_pct, stats.nodes_touched, stats.nodes_skipped, prune_ms);
					if (stats.nodes_skipped > 0)
						LOGW("HNSW prune skipped {} nodes (level-0 capacity over limit)",
						     stats.nodes_skipped);
				}
				catch (const std::exception& e)
				{
					LOGW("HNSW level0 prune failed, keeping current index: {}", e.what());
				}
				catch (...)
				{
					LOGW("HNSW level0 prune failed, keeping current index");
				}
			}
		}
	}

#ifdef _CVAT_DEBUG_LOG
    auto __build_index_time_len = std::chrono::steady_clock::now() - __begin_time;
    printf("[DEBUG] 索引构建耗时：%lld ms\n", std::chrono::duration_cast<std::chrono::milliseconds>(__build_index_time_len).count());
#endif

	m_index = std::move(idx);
	m_train_descriptors = train_descriptors;
}

bool FaissIndexedMatcher::try_load(const fs::path& path, const cv::Mat& train_descriptors)
{
	if (train_descriptors.empty()) return false;
	if (cache_hit(m_index, m_train_descriptors, train_descriptors)) return true;

	try {
		auto idx = std::unique_ptr<faiss::IndexBinary>(faiss::read_index_binary(path.u8string().c_str()));
		if (idx) {
			m_index = std::move(idx);
			m_train_descriptors = train_descriptors;
			return true;
		}
	} catch (...) {}
	return false;
}

bool FaissIndexedMatcher::save(const fs::path& path)
{
	if (!m_index) return false;
	try {
		faiss::write_index_binary(m_index.get(), path.u8string().c_str());
		return true;
	} catch (...) {}
	return false;
}

bool FaissIndexedMatcher::serialize_to_memory(std::vector<uint8_t>& out)
{
	out.clear();
	if (!m_index) return false;
	try {
		faiss::VectorIOWriter writer;
		faiss::write_index_binary(m_index.get(), &writer);
		out = std::move(writer.data);
		return true;
	} catch (...) {}
	return false;
}

bool FaissIndexedMatcher::try_load_from_memory(const std::vector<uint8_t>& data, const cv::Mat& train_descriptors)
{
	if (data.empty() || train_descriptors.empty()) return false;
	if (cache_hit(m_index, m_train_descriptors, train_descriptors)) return true;

	try {
		MemoryIOReader reader;
		reader.ptr = data.data();
		reader.size = data.size();
		auto idx = std::unique_ptr<faiss::IndexBinary>(faiss::read_index_binary(&reader));
		if (idx) {
			m_index = std::move(idx);
			m_train_descriptors = train_descriptors;
			return true;
		}
	} catch (...) {}
	return false;
}

bool FaissIndexedMatcher::empty() const
{
	return !m_index || m_index->ntotal == 0;
}

std::vector<std::vector<cv::DMatch>> FaissIndexedMatcher::knnmatch(const cv::Mat& query_descriptors, int k)
{
	std::vector<std::vector<cv::DMatch>> result;
	if (query_descriptors.empty()) return result;

	if (!m_index || m_index->ntotal == 0) return result;

	int nq = query_descriptors.rows;
	auto* q = reinterpret_cast<const uint8_t*>(query_descriptors.data);
	std::vector<faiss::idx_t> indices(nq * k);
	std::vector<int32_t> distances(nq * k);

	// 全局匹配是兜底路径，限制 OpenMP 线程数，避免搜索瞬间占满 CPU 造成游戏卡顿。
	ScopedOmpThreadCap thread_cap(m_max_search_threads);
	m_index->search(nq, q, k, distances.data(), indices.data());

	result.resize(nq);
	for (int i = 0; i < nq; ++i) {
		result[i].reserve(k);
		for (int j = 0; j < k; ++j) {
			auto tidx = indices[i * k + j];
			if (tidx >= 0)
				result[i].emplace_back(i, static_cast<int>(tidx), static_cast<float>(distances[i * k + j]));
		}
	}
	return result;
}

std::vector<cv::DMatch> FaissIndexedMatcher::match(const cv::Mat& query_descriptors)
{
	auto knn = knnmatch(query_descriptors, 1);
	std::vector<cv::DMatch> result;
	result.reserve(knn.size());
	for (auto& row : knn)
		if (!row.empty()) result.push_back(row[0]);
	return result;
}

// ===== 工厂函数 =====

namespace faiss_factory {
	FaissIndexedMatcher::FactoryFunc ivf(int nlist)
	{
		return [nlist](int d, int nb) ->std::unique_ptr<faiss::IndexBinary>
		{
			int nl = nlist > 0 ? nlist : static_cast<int>(std::sqrt(nb));
            auto* floatIndex = new faiss::IndexBinaryFlat(d);
			auto idx = std::make_unique<faiss::IndexBinaryIVF>(floatIndex, d, nl);
			idx->own_fields = true;
			return idx;
		};
	}

	FaissIndexedMatcher::FactoryFunc hnsw(int M)
	{
		return [M](int d, int /*nb*/) -> std::unique_ptr<faiss::IndexBinary> {
			auto idx = std::make_unique<faiss::IndexBinaryHNSW>(d, M);
			idx->own_fields = true;
			return idx;
		};
	}

	FaissIndexedMatcher::FactoryFunc hash(int nhash, int b)
	{
		return [nhash, b](int d, int nb) -> std::unique_ptr<faiss::IndexBinary> {
			int _b = b == 0 ? 32 : b;
			int _nhash = nhash == 0 ? d / _b : nhash;
			return std::make_unique<faiss::IndexBinaryMultiHash>(d, _nhash, _b);
		};
	}

} // namespace faiss_factory
