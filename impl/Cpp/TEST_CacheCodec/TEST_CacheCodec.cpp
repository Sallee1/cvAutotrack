// 单文件压缩缓存（.zstd）无损往返验证：
//   1. 解析旧格式 cvAutoTrack_Cache.xml（keypoints / LSH / block 元数据）
//   2. 读取 cvAutoTrack_Cache.faiss，其中 xb 即描述子（与 XML 内 TIFF 完全相同）
//   3. CacheCodec::save → CacheCodec::load
//   4. 校验所有结构逐项相等，且重建出的 faiss 字节与原文件完全一致，并打印耗时

#include <opencv2/core.hpp>
#include "resources/CacheCodec.h"

#include <faiss/IndexBinary.h>
#include <faiss/impl/io.h>
#include <faiss/index_io.h>

#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")

namespace fs = std::filesystem;
using TianLi::CacheCodec::CompactCacheData;

namespace
{
	struct R
	{
		const uint8_t* p = nullptr;
		size_t n = 0;
		size_t off = 0;
		bool ok = true;

		R() = default;
		R(const uint8_t* d, size_t s) : p(d), n(s) {}

		void align() { off = (off + 3) & ~size_t(3); }
		bool avail(size_t k) const { return ok && off <= n && k <= n - off; }

		uint32_t rawU32()
		{
			if (!avail(4)) { ok = false; return 0; }
			uint32_t v; std::memcpy(&v, p + off, 4); off += 4; return v;
		}
		uint64_t rawU64()
		{
			if (!avail(8)) { ok = false; return 0; }
			uint64_t v; std::memcpy(&v, p + off, 8); off += 8; return v;
		}
		int64_t rawI64() { return (int64_t)rawU64(); }
		uint8_t rawU8() { if (!avail(1)) { ok = false; return 0; } return p[off++]; }
		void skip(size_t k) { if (!avail(k)) { ok = false; return; } off += k; }

		uint32_t u32() { align(); return rawU32(); }
		int32_t i32() { return (int32_t)u32(); }

		std::string str()
		{
			align();
			uint32_t len = rawU32();
			if (!avail(len)) { ok = false; return {}; }
			std::string s((const char*)p + off, len); off += len;
			if (!s.empty() && s.back() == '\0') s.pop_back();
			return s;
		}
		std::vector<uint8_t> blob()
		{
			align();
			uint32_t len = rawU32();
			if (!avail(len)) { ok = false; return {}; }
			std::vector<uint8_t> b(p + off, p + off + len); off += len;
			return b;
		}
		std::vector<int32_t> ivec()
		{
			align();
			uint32_t cnt = rawU32();
			std::vector<int32_t> v(cnt);
			if (cnt && !avail((size_t)cnt * 4)) { ok = false; return {}; }
			if (cnt) std::memcpy(v.data(), p + off, (size_t)cnt * 4);
			off += (size_t)cnt * 4;
			return v;
		}
	};

	bool readFile(const fs::path& path, std::vector<uint8_t>& out)
	{
		std::ifstream ifs(path, std::ios::binary);
		if (!ifs) return false;
		ifs.seekg(0, std::ios::end);
		auto len = ifs.tellg();
		if (len < 0) return false;
		ifs.seekg(0, std::ios::beg);
		out.resize((size_t)len);
		if (len) ifs.read((char*)out.data(), len);
		return (bool)ifs;
	}

	bool parseLegacyXml(const fs::path& path, CompactCacheData& d, size_t& descBytes)
	{
		std::vector<uint8_t> raw;
		if (!readFile(path, raw)) return false;

		R r(raw.data(), raw.size());
		d.build_time = r.str();
		d.build_version = r.str();

		auto kpBlob = r.blob();
		auto tiffBlob = r.blob();
		descBytes = tiffBlob.size();

		d.map_size = { r.i32(), r.i32() };
		d.map_origin = { r.i32(), r.i32() };
		d.lsh_cell = { r.i32(), r.i32() };
		d.lsh_grid_dims = { r.i32(), r.i32() };
		d.lsh_cell_offsets = r.ivec();
		d.lsh_kp_indices = r.ivec();

		uint32_t rects = r.u32();
		if (rects > 10000000u) return false;
		d.block_rects.resize(rects);
		for (auto& rc : d.block_rects)
		{
			rc.x = r.i32(); rc.y = r.i32(); rc.width = r.i32(); rc.height = r.i32();
		}
		d.block_offsets = r.ivec();
		d.build_version_end = r.str();
		r.align();

		if (!r.ok || r.off != r.n) return false;
		if (kpBlob.size() % sizeof(cv::KeyPoint) != 0) return false;

		d.keypoints.resize(kpBlob.size() / sizeof(cv::KeyPoint));
		if (!kpBlob.empty()) std::memcpy(d.keypoints.data(), kpBlob.data(), kpBlob.size());
		return true;
	}

	struct FaissXb
	{
		int32_t d = 0;
		int32_t code_size = 0;
		int64_t ntotal = 0;
		std::vector<uint8_t> xb;
	};

	bool parseFaissXb(const std::vector<uint8_t>& raw, FaissXb& f)
	{
		R r(raw.data(), raw.size());
		if (!r.avail(4) || std::memcmp(r.p, "IBHf", 4) != 0) return false;
		r.skip(4);
		f.d = r.rawU32(); f.code_size = r.rawU32(); f.ntotal = r.rawI64();
		r.rawU8(); r.rawU32();
		if (!r.ok) return false;

		uint64_t np = r.rawU64(); r.skip((size_t)np * 8);
		uint64_t nc = r.rawU64(); r.skip((size_t)nc * 4);
		uint64_t nl = r.rawU64(); r.skip((size_t)nl * 4);
		uint64_t no = r.rawU64(); r.skip((size_t)no * 8);
		uint64_t nn = r.rawU64(); r.skip((size_t)nn * 4);
		r.skip(5 * 4);
		if (!r.ok || !r.avail(4) || std::memcmp(r.p + r.off, "IBxF", 4) != 0) return false;
		r.skip(4);
		r.rawU32(); r.rawU32(); r.rawI64(); r.rawU8(); r.rawU32();
		uint64_t xblen = r.rawU64();
		if (!r.ok || !r.avail((size_t)xblen)) return false;
		f.xb.assign(r.p + r.off, r.p + r.off + xblen);
		r.off += (size_t)xblen;
		return r.ok && r.off == r.n && (int64_t)xblen == f.ntotal * f.code_size;
	}

	bool sameKeypoints(const std::vector<cv::KeyPoint>& a, const std::vector<cv::KeyPoint>& b)
	{
		if (a.size() != b.size()) return false;
		for (size_t i = 0; i < a.size(); ++i)
		{
			if (a[i].pt.x != b[i].pt.x || a[i].pt.y != b[i].pt.y) return false;
			if (a[i].size != b[i].size || a[i].angle != b[i].angle) return false;
			if (a[i].response != b[i].response || a[i].octave != b[i].octave) return false;
			if (a[i].class_id != b[i].class_id) return false;
		}
		return true;
	}

	bool sameMat(const cv::Mat& a, const cv::Mat& b)
	{
		if (a.rows != b.rows || a.cols != b.cols || a.type() != b.type()) return false;
		for (int i = 0; i < a.rows; ++i)
			if (std::memcmp(a.ptr(i), b.ptr(i), (size_t)a.cols * a.elemSize()) != 0) return false;
		return true;
	}

	void printMem(const char* tag)
	{
		PROCESS_MEMORY_COUNTERS pmc{};
		if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
		{
			std::cout << "  mem[" << tag << "] ws=" << pmc.WorkingSetSize / 1024 / 1024
				<< "MB peak=" << pmc.PeakWorkingSetSize / 1024 / 1024
				<< "MB private=" << pmc.PagefileUsage / 1024 / 1024 << "MB\n";
		}
	}

	// 与 FaissIndexedMatcher::MemoryIOReader 相同的零拷贝读取语义
	struct MemReader : faiss::IOReader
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
}

int main(int argc, char** argv)
{
	if (argc < 4)
	{
		std::cout << "usage: TEST_CacheCodec <cvAutoTrack_Cache.xml> <cvAutoTrack_Cache.faiss> <out.zstd>\n";
		return 2;
	}
	const fs::path xmlPath = argv[1];
	const fs::path faissPath = argv[2];
	const fs::path outPath = argv[3];

	std::vector<uint8_t> faissBytes;
	if (!readFile(faissPath, faissBytes)) { std::cout << "read faiss failed\n"; return 3; }

	FaissXb f;
	if (!parseFaissXb(faissBytes, f)) { std::cout << "parse faiss failed\n"; return 4; }

	CompactCacheData data;
	size_t tiffBytes = 0;
	if (!parseLegacyXml(xmlPath, data, tiffBytes)) { std::cout << "parse xml failed\n"; return 5; }
	if ((int64_t)data.keypoints.size() != f.ntotal || f.code_size != 32)
	{
		std::cout << "xml/faiss mismatch\n";
		return 6;
	}

	// xb 与 XML 内 TIFF 描述子逐字节相同（已验证），直接用 xb 作为描述子
	data.descriptors = cv::Mat((int)f.ntotal, f.code_size, CV_8U);
	std::memcpy(data.descriptors.data, f.xb.data(), f.xb.size());

	std::cout << "n=" << f.ntotal << " cols=" << f.code_size
		<< " xml=" << (double)tiffBytes / 1e6 << "MB(tiff)"
		<< " faiss=" << (double)faissBytes.size() / 1e6 << "MB\n";
	printMem("parsed");

	using clock = std::chrono::steady_clock;
	auto t0 = clock::now();
	if (!TianLi::CacheCodec::save(outPath, data, faissBytes))
	{
		std::cout << "SAVE FAILED\n";
		return 7;
	}
	auto t1 = clock::now();
	printMem("after-save");

	// 版本快速读取
	CompactCacheData probe;
	std::vector<uint8_t> dummy;
	if (!TianLi::CacheCodec::load(outPath, probe, dummy, true) ||
		probe.build_version != data.build_version)
	{
		std::cout << "VERSION_ONLY LOAD FAILED\n";
		return 8;
	}

	auto t2 = clock::now();
	CompactCacheData back;
	std::vector<uint8_t> rebuilt;
	if (!TianLi::CacheCodec::load(outPath, back, rebuilt, false))
	{
		std::cout << "LOAD FAILED\n";
		return 9;
	}
	auto t3 = clock::now();
	printMem("after-load");

	bool ok = true;
	ok = ok && back.build_time == data.build_time;
	ok = ok && back.build_version == data.build_version;
	ok = ok && back.build_version_end == data.build_version_end;
	ok = ok && back.map_size == data.map_size;
	ok = ok && back.map_origin == data.map_origin;
	ok = ok && back.lsh_cell == data.lsh_cell;
	ok = ok && back.lsh_grid_dims == data.lsh_grid_dims;
	ok = ok && back.lsh_cell_offsets == data.lsh_cell_offsets;
	ok = ok && back.lsh_kp_indices == data.lsh_kp_indices;
	ok = ok && back.block_rects == data.block_rects;
	ok = ok && back.block_offsets == data.block_offsets;
	ok = ok && sameKeypoints(back.keypoints, data.keypoints);
	ok = ok && sameMat(back.descriptors, data.descriptors);
	ok = ok && rebuilt.size() == faissBytes.size();
	ok = ok && std::memcmp(rebuilt.data(), faissBytes.data(), rebuilt.size()) == 0;

	// faiss 实际读取重建字节（等价于 FaissIndexedMatcher::try_load_from_memory 的路径）
	bool faissOk = false;
	if (ok)
	{
		try
		{
			MemReader mr;
			mr.ptr = rebuilt.data();
			mr.size = rebuilt.size();
			std::unique_ptr<faiss::IndexBinary> idx(faiss::read_index_binary(&mr));
			faissOk = idx && idx->ntotal == f.ntotal && idx->d == f.d;
		}
		catch (...)
		{
			faissOk = false;
		}
	}
	ok = ok && faissOk;

	// 释放测试自身持有的大缓冲，观察解压/重建临时内存是否已归还
	std::vector<uint8_t>().swap(rebuilt);
	std::vector<uint8_t>().swap(faissBytes);
	std::vector<uint8_t>().swap(f.xb);
	data = CompactCacheData{};
	back = CompactCacheData{};
	printMem("released");

	std::error_code ec;
	auto fileSize = fs::file_size(outPath, ec);

	std::cout << "container=" << ((ec ? 0.0 : (double)fileSize / 1e6)) << "MB"
		<< "  save=" << std::chrono::duration<double>(t1 - t0).count() << "s"
		<< "  version_only=" << std::chrono::duration<double>(t2 - t1).count() << "s"
		<< "  load=" << std::chrono::duration<double>(t3 - t2).count() << "s\n";
	std::cout << (ok ? "PASS: all structures identical + faiss bytes byte-identical\n"
	                 : "FAIL: mismatch\n");
	return ok ? 0 : 10;
}
