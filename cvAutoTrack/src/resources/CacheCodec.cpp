#include "CacheCodec.h"

#include <zstd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace TianLi::CacheCodec
{
	namespace
	{
		// ------------------------------------------------------------------
		// 小端读写
		// ------------------------------------------------------------------
		struct Writer
		{
			std::vector<uint8_t> buf;

			// 比较模式：不收集输出，而是逐字节与 expect 比对，避免为大对象重建副本
			const uint8_t* expect = nullptr;
			size_t expectN = 0;
			size_t pos = 0;
			bool mismatch = false;

			void raw(const void* p, size_t n)
			{
				if (n == 0) return;
				if (expect)
				{
					if (pos > expectN || n > expectN - pos ||
						std::memcmp(expect + pos, p, n) != 0)
						mismatch = true;
					pos += n;
					return;
				}
				const auto* q = static_cast<const uint8_t*>(p);
				buf.insert(buf.end(), q, q + n);
			}
			void u8(uint8_t v) { raw(&v, 1); }
			void u32(uint32_t v)
			{
				uint8_t b[4] = { uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24) };
				raw(b, 4);
			}
			void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
			void u64(uint64_t v)
			{
				uint8_t b[8];
				for (int i = 0; i < 8; ++i) b[i] = uint8_t(v >> (8 * i));
				raw(b, 8);
			}
			void i64(int64_t v) { u64(static_cast<uint64_t>(v)); }
			void f32(float v) { uint32_t x; std::memcpy(&x, &v, 4); u32(x); }
			void f64(double v) { uint64_t x; std::memcpy(&x, &v, 8); u64(x); }
			void str(const std::string& s)
			{
				u32(static_cast<uint32_t>(s.size()));
				raw(s.data(), s.size());
			}
		};

		struct Reader
		{
			const uint8_t* p = nullptr;
			size_t n = 0;
			size_t off = 0;
			bool ok = true;

			Reader() = default;
			Reader(const void* data, size_t size)
				: p(static_cast<const uint8_t*>(data)), n(size) {}

			bool avail(size_t k) const { return ok && off <= n && k <= n - off; }

			uint8_t u8()
			{
				if (!avail(1)) { ok = false; return 0; }
				return p[off++];
			}
			uint32_t u32()
			{
				if (!avail(4)) { ok = false; return 0; }
				uint32_t v = 0;
				for (int i = 0; i < 4; ++i) v |= uint32_t(p[off++]) << (8 * i);
				return v;
			}
			int32_t i32() { return static_cast<int32_t>(u32()); }
			uint64_t u64()
			{
				if (!avail(8)) { ok = false; return 0; }
				uint64_t v = 0;
				for (int i = 0; i < 8; ++i) v |= uint64_t(p[off++]) << (8 * i);
				return v;
			}
			int64_t i64() { return static_cast<int64_t>(u64()); }
			float f32() { uint32_t x = u32(); float v; std::memcpy(&v, &x, 4); return v; }
			double f64() { uint64_t x = u64(); double v; std::memcpy(&v, &x, 8); return v; }
			std::string str()
			{
				uint32_t len = u32();
				if (!ok || !avail(len)) { ok = false; return {}; }
				std::string s(reinterpret_cast<const char*>(p + off), len);
				off += len;
				return s;
			}
			const uint8_t* bytes(size_t k)
			{
				if (!avail(k)) { ok = false; return nullptr; }
				const uint8_t* q = p + off;
				off += k;
				return q;
			}
		};

		// ------------------------------------------------------------------
		// zstd 封装
		// ------------------------------------------------------------------
		bool zstdCompress(const uint8_t* src, size_t n, int level, std::vector<uint8_t>& out)
		{
			out.clear();
			size_t cap = ZSTD_compressBound(n);
			out.resize(cap);
			size_t r = ZSTD_compress(out.data(), cap, src, n, level);
			if (ZSTD_isError(r)) { out.clear(); return false; }
			out.resize(r);
			return true;
		}

		bool zstdDecompress(const uint8_t* src, size_t n, size_t rawN, std::vector<uint8_t>& out)
		{
			out.clear();
			out.resize(rawN);
			size_t r = ZSTD_decompress(out.data(), rawN, src, n);
			if (ZSTD_isError(r) || r != rawN) { out.clear(); return false; }
			return true;
		}

		// ------------------------------------------------------------------
		// faiss IBHf 索引：解析 + 逐字节重建
		// ------------------------------------------------------------------
		struct FaissIndex
		{
			int32_t d = 0;
			int32_t code_size = 0;
			int64_t ntotal = 0;
			uint8_t is_trained = 0;
			int32_t metric = 0;

			std::vector<double> assign_probas;
			std::vector<int32_t> cum;
			std::vector<int32_t> levels;
			std::vector<uint64_t> offsets;
			std::vector<int32_t> neighbors;

			int32_t entry_point = 0;
			int32_t max_level = -1;
			int32_t efConstruction = 0;
			int32_t efSearch = 0;
			int32_t upper_beam = 1;

			int32_t sd = 0;
			int32_t scs = 0;
			int64_t snt = 0;
			uint8_t st = 0;
			int32_t sm = 0;

			std::vector<uint8_t> xb;

			bool parse(const std::vector<uint8_t>& raw)
			{
				Reader r(raw.data(), raw.size());
				const uint8_t* fc = r.bytes(4);
				if (!fc || std::memcmp(fc, "IBHf", 4) != 0) return false;

				d = r.i32(); code_size = r.i32(); ntotal = r.i64();
				is_trained = r.u8(); metric = r.i32();
				if (!r.ok || d <= 0 || code_size <= 0 || ntotal <= 0) return false;
				if (code_size != d / 8) return false;

				uint64_t np = r.u64();
				if (!r.ok || np > 4096) return false;
				assign_probas.resize(np);
				for (uint64_t i = 0; i < np; ++i) assign_probas[i] = r.f64();

				uint64_t nc = r.u64();
				if (!r.ok || nc > 4096 || nc < 2) return false;
				cum.resize(nc);
				for (uint64_t i = 0; i < nc; ++i) cum[i] = r.i32();

				uint64_t nl = r.u64();
				if (!r.ok || nl > (uint64_t)std::numeric_limits<int32_t>::max()) return false;
				{
					const uint8_t* q = r.bytes(nl * 4);
					if (!q) return false;
					levels.resize(nl);
					std::memcpy(levels.data(), q, nl * 4);
				}
				uint64_t no = r.u64();
				if (!r.ok || no != nl + 1) return false;
				{
					const uint8_t* q = r.bytes(no * 8);
					if (!q) return false;
					offsets.resize(no);
					std::memcpy(offsets.data(), q, no * 8);
				}
				uint64_t nn = r.u64();
				if (!r.ok || nn > (uint64_t)std::numeric_limits<int32_t>::max()) return false;
				{
					const uint8_t* q = r.bytes(nn * 4);
					if (!q) return false;
					neighbors.resize(nn);
					std::memcpy(neighbors.data(), q, nn * 4);
				}

				entry_point = r.i32(); max_level = r.i32();
				efConstruction = r.i32(); efSearch = r.i32(); upper_beam = r.i32();

				const uint8_t* sfc = r.bytes(4);
				if (!sfc || std::memcmp(sfc, "IBxF", 4) != 0) return false;
				sd = r.i32(); scs = r.i32(); snt = r.i64();
				st = r.u8(); sm = r.i32();
				uint64_t xblen = r.u64();
				if (!r.ok) return false;
				const uint8_t* xq = r.bytes(xblen);
				if (!xq) return false;
				xb.assign(xq, xq + xblen);

				if (r.off != raw.size()) return false;
				return validate();
			}

			bool validate() const
			{
				if (levels.size() != (size_t)ntotal) return false;
				if (offsets.size() != levels.size() + 1) return false;
				if (offsets.empty() || offsets[0] != 0) return false;
				if (offsets.back() != neighbors.size()) return false;
				if (xb.size() != (size_t)ntotal * code_size) return false;
				if (cum.size() < 2 || cum[0] != 0) return false;
				for (size_t i = 1; i < cum.size(); ++i)
					if (cum[i] <= cum[i - 1]) return false;
				for (int32_t lv : levels)
					if (lv <= 0 || (size_t)lv >= cum.size()) return false;
				return true;
			}

			void writeTo(Writer& w) const
			{
				w.raw("IBHf", 4);
				w.i32(d); w.i32(code_size); w.i64(ntotal); w.u8(is_trained); w.i32(metric);
				w.u64(assign_probas.size());
				w.raw(assign_probas.data(), assign_probas.size() * sizeof(double));
				w.u64(cum.size());
				w.raw(cum.data(), cum.size() * sizeof(int32_t));
				w.u64(levels.size());
				w.raw(levels.data(), levels.size() * sizeof(int32_t));
				w.u64(offsets.size());
				w.raw(offsets.data(), offsets.size() * sizeof(uint64_t));
				w.u64(neighbors.size());
				w.raw(neighbors.data(), neighbors.size() * sizeof(int32_t));
				w.i32(entry_point); w.i32(max_level); w.i32(efConstruction);
				w.i32(efSearch); w.i32(upper_beam);
				w.raw("IBxF", 4);
				w.i32(sd); w.i32(scs); w.i64(snt); w.u8(st); w.i32(sm);
				w.u64(xb.size());
				w.raw(xb.data(), xb.size());
			}

			bool build(std::vector<uint8_t>& out) const
			{
				Writer w;
				writeTo(w);
				out = std::move(w.buf);
				return true;
			}

			// 校验“解析→重建”与原始字节完全一致（不分配完整副本）
			bool verify(const std::vector<uint8_t>& raw) const
			{
				Writer w;
				w.expect = raw.data();
				w.expectN = raw.size();
				writeTo(w);
				return !w.mismatch && w.pos == w.expectN;
			}
		};

		// ------------------------------------------------------------------
		// 邻居分段结构（每 node 按 level 分段）
		// ------------------------------------------------------------------
		struct SegmentLayout
		{
			std::vector<uint64_t> seg_start;   // 在 neighbors 中的起始槽位
			std::vector<int32_t> seg_size;     // 该段槽位数（64/32/...）
			std::vector<uint8_t> kseg;         // 每段有效邻居数
			std::vector<int32_t> ids;          // 有效邻居 ID（按槽位顺序）

			bool build(const FaissIndex& f)
			{
				seg_start.clear(); seg_size.clear(); kseg.clear(); ids.clear();
				size_t n = f.levels.size();
				size_t totalSeg = 0;
				for (int32_t lv : f.levels) totalSeg += (size_t)lv;
				if (totalSeg > (size_t)1 << 24) return false;

				seg_start.reserve(totalSeg);
				seg_size.reserve(totalSeg);

				for (size_t i = 0; i < n; ++i)
				{
					uint64_t base = f.offsets[i];
					int32_t lv = f.levels[i];
					for (int32_t l = 0; l < lv; ++l)
					{
						int32_t sz = f.cum[l + 1] - f.cum[l];
						if (sz <= 0 || (uint64_t)sz > f.offsets[i + 1] - base) return false;
						seg_start.push_back(base + (uint64_t)f.cum[l]);
						seg_size.push_back(sz);
					}
				}

				kseg.resize(totalSeg);
				ids.reserve(f.neighbors.size());
				for (size_t s = 0; s < totalSeg; ++s)
				{
					uint64_t a = seg_start[s];
					int32_t sz = seg_size[s];
					if (a + (uint64_t)sz > f.neighbors.size()) return false;
					int cnt = 0;
					bool sawEmpty = false;
					for (int32_t t = 0; t < sz; ++t)
					{
						int32_t v = f.neighbors[a + t];
						if (v >= 0)
						{
							if (sawEmpty) return false;  // 有效项必须在段首连续，才能无损重建 -1 填充
							if ((size_t)v >= n) return false;
							ids.push_back(v);
							++cnt;
						}
						else
						{
							sawEmpty = true;
						}
					}
					kseg[s] = (uint8_t)cnt;
				}
				return true;
			}

			// 仅用于编码端自校验：用 kseg+ids 重建邻居数组，必须与原数组逐字节一致
			bool verify(const FaissIndex& f) const
			{
				std::vector<int32_t> rebuilt(f.neighbors.size(), -1);
				size_t ip = 0;
				for (size_t s = 0; s < seg_start.size(); ++s)
				{
					uint64_t a = seg_start[s];
					int cnt = kseg[s];
					for (int t = 0; t < cnt; ++t)
					{
						if (ip >= ids.size()) return false;
						rebuilt[a + t] = ids[ip++];
					}
				}
				if (ip != ids.size()) return false;
				return rebuilt.size() == f.neighbors.size()
					&& std::memcmp(rebuilt.data(), f.neighbors.data(), rebuilt.size() * sizeof(int32_t)) == 0;
			}
		};

		// ------------------------------------------------------------------
		// 变长位打包
		// ------------------------------------------------------------------
		void packIds(const std::vector<int32_t>& ids, int bits, std::vector<uint8_t>& out)
		{
			out.clear();
			out.reserve((ids.size() * (size_t)bits + 7) / 8);
			uint64_t acc = 0;
			int nb = 0;
			for (int32_t v : ids)
			{
				acc |= uint64_t(uint32_t(v)) << nb;
				nb += bits;
				while (nb >= 8)
				{
					out.push_back(uint8_t(acc));
					acc >>= 8;
					nb -= 8;
				}
			}
			if (nb > 0) out.push_back(uint8_t(acc));
		}

		bool unpackIds(const uint8_t* p, size_t nbytes, size_t count, int bits, std::vector<int32_t>& out)
		{
			if (bits <= 0 || bits > 31) return false;
			out.resize(count);
			const uint64_t mask = (uint64_t(1) << bits) - 1;
			uint64_t acc = 0;
			int nb = 0;
			size_t pos = 0;
			for (size_t i = 0; i < count; ++i)
			{
				while (nb < bits)
				{
					if (pos >= nbytes) return false;
					acc |= uint64_t(p[pos++]) << nb;
					nb += 8;
				}
				out[i] = int32_t(acc & mask);
				acc >>= bits;
				nb -= bits;
			}
			return true;
		}

		// ------------------------------------------------------------------
		// 参考邻居：id < i 的最大邻居；无则 i-1（i=0 用自身）。
		// 该规则只依赖图结构，解码端可完全复现，不需要额外存储参考索引。
		// ------------------------------------------------------------------
		void buildRefs(const FaissIndex& f, std::vector<int32_t>& refs)
		{
			size_t n = f.levels.size();
			refs.resize(n);
			for (size_t i = 0; i < n; ++i)
			{
				int32_t r = -1;
				uint64_t a = f.offsets[i];
				uint64_t b = f.offsets[i + 1];
				for (uint64_t j = a; j < b; ++j)
				{
					int32_t v = f.neighbors[j];
					if (v >= 0 && (size_t)v < i && v > r) r = v;
				}
				if (r < 0) r = (i == 0) ? 0 : int32_t(i - 1);
				refs[i] = r;
			}
		}

		// ------------------------------------------------------------------
		// LSH 网格重建（与 KeypointGridLSH::build 的 cell_index 完全一致）
		// ------------------------------------------------------------------
		bool deriveLsh(const std::vector<cv::KeyPoint>& kps, cv::Point2i origin, cv::Size2i cell,
		               int gw, int gh, std::vector<int>& cell_offsets, std::vector<int>& kp_indices)
		{
			if (gw <= 0 || gh <= 0 || cell.width <= 0 || cell.height <= 0) return false;

			const int cells = gw * gh;
			std::vector<int> counts(cells, 0);
			std::vector<int> cellOf(kps.size(), 0);

			for (size_t i = 0; i < kps.size(); ++i)
			{
				const cv::Point2f& pt = kps[i].pt;
				int cx = std::clamp(int((pt.x - origin.x) / cell.width), 0, gw - 1);
				int cy = std::clamp(int((pt.y - origin.y) / cell.height), 0, gh - 1);
				int c = cy * gw + cx;
				cellOf[i] = c;
				++counts[c];
			}

			cell_offsets.assign(cells + 1, 0);
			for (int i = 0; i < cells; ++i) cell_offsets[i + 1] = cell_offsets[i] + counts[i];

			std::vector<int> cursor = cell_offsets;
			kp_indices.resize(kps.size());
			for (size_t i = 0; i < kps.size(); ++i)
			{
				int c = cellOf[i];
				kp_indices[cursor[c]++] = int(i);
			}
			return true;
		}

		// ------------------------------------------------------------------
		// 元数据
		// ------------------------------------------------------------------
		struct Meta
		{
			std::string bt, bv, bve;
			int32_t map_w = 0, map_h = 0;
			int32_t ox = 0, oy = 0;
			int32_t cw = 0, ch = 0;
			int32_t gw = 0, gh = 0;
			std::vector<cv::Rect2i> block_rects;
			std::vector<int32_t> block_offsets;

			uint64_t n = 0;
			uint32_t kp_size_bytes = 0;
			int32_t cols = 0;
			int32_t desc_type = 0;
			float kp_size = 0.f;
			float kp_angle = 0.f;
			int32_t kp_octave = 0;
			int32_t kp_class_id = 0;
			uint8_t id_bits = 0;

			uint64_t seg_count = 0;
			uint64_t valid_count = 0;
			uint64_t total_slots = 0;

			int32_t fd = 0, fcs = 0;
			int64_t fnt = 0;
			uint8_t fit = 0;
			int32_t fmetric = 0;
			std::vector<double> probas;
			std::vector<int32_t> cum;
			int32_t ep = 0, ml = -1, efc = 0, efs = 0, ub = 1;
			int32_t sd = 0, scs = 0;
			int64_t snt = 0;
			uint8_t st = 0;
			int32_t sm = 0;

			void write(Writer& w) const
			{
				w.str(bt); w.str(bv); w.str(bve);
				w.i32(map_w); w.i32(map_h);
				w.i32(ox); w.i32(oy);
				w.i32(cw); w.i32(ch);
				w.i32(gw); w.i32(gh);
				w.u32(uint32_t(block_rects.size()));
				for (const auto& r : block_rects) { w.i32(r.x); w.i32(r.y); w.i32(r.width); w.i32(r.height); }
				w.u32(uint32_t(block_offsets.size()));
				for (int32_t v : block_offsets) w.i32(v);

				w.u64(n);
				w.u32(kp_size_bytes);
				w.i32(cols);
				w.i32(desc_type);
				w.f32(kp_size);
				w.f32(kp_angle);
				w.i32(kp_octave);
				w.i32(kp_class_id);
				w.u8(id_bits);
				w.u8(0); w.u8(0); w.u8(0);

				w.u64(seg_count);
				w.u64(valid_count);
				w.u64(total_slots);

				w.i32(fd); w.i32(fcs); w.i64(fnt); w.u8(fit); w.i32(fmetric);
				w.u32(uint32_t(probas.size()));
				for (double v : probas) w.f64(v);
				w.u32(uint32_t(cum.size()));
				for (int32_t v : cum) w.i32(v);
				w.i32(ep); w.i32(ml); w.i32(efc); w.i32(efs); w.i32(ub);
				w.i32(sd); w.i32(scs); w.i64(snt); w.u8(st); w.i32(sm);
			}

			bool read(Reader& r)
			{
				bt = r.str(); bv = r.str(); bve = r.str();
				map_w = r.i32(); map_h = r.i32();
				ox = r.i32(); oy = r.i32();
				cw = r.i32(); ch = r.i32();
				gw = r.i32(); gh = r.i32();
				uint32_t rc = r.u32();
				if (!r.ok || rc > 10000000u) return false;
				block_rects.resize(rc);
				for (auto& rect : block_rects)
				{
					rect.x = r.i32(); rect.y = r.i32(); rect.width = r.i32(); rect.height = r.i32();
				}
				uint32_t boc = r.u32();
				if (!r.ok || boc > 10000000u) return false;
				block_offsets.resize(boc);
				for (auto& v : block_offsets) v = r.i32();

				n = r.u64();
				kp_size_bytes = r.u32();
				cols = r.i32();
				desc_type = r.i32();
				kp_size = r.f32();
				kp_angle = r.f32();
				kp_octave = r.i32();
				kp_class_id = r.i32();
				id_bits = r.u8();
				r.u8(); r.u8(); r.u8();

				seg_count = r.u64();
				valid_count = r.u64();
				total_slots = r.u64();

				fd = r.i32(); fcs = r.i32(); fnt = r.i64(); fit = r.u8(); fmetric = r.i32();
				uint32_t pc = r.u32();
				if (!r.ok || pc > 4096u) return false;
				probas.resize(pc);
				for (auto& v : probas) v = r.f64();
				uint32_t cc = r.u32();
				if (!r.ok || cc > 4096u || cc < 2) return false;
				cum.resize(cc);
				for (auto& v : cum) v = r.i32();
				ep = r.i32(); ml = r.i32(); efc = r.i32(); efs = r.i32(); ub = r.i32();
				sd = r.i32(); scs = r.i32(); snt = r.i64(); st = r.u8(); sm = r.i32();
				return r.ok;
			}
		};

		constexpr uint32_t kFlagLshStored = 1u << 0;
		constexpr uint32_t kFlagKeypointsRaw = 1u << 1;

		// ------------------------------------------------------------------
		// 容器 section 读写
		// ------------------------------------------------------------------
		bool writeSection(std::ofstream& ofs, const std::vector<uint8_t>& raw, int level)
		{
			std::vector<uint8_t> comp;
			if (!zstdCompress(raw.data(), raw.size(), level, comp)) return false;
			uint64_t rawN = raw.size();
			uint64_t compN = comp.size();
			ofs.write(reinterpret_cast<const char*>(&rawN), 8);
			ofs.write(reinterpret_cast<const char*>(&compN), 8);
			ofs.write(reinterpret_cast<const char*>(comp.data()), (std::streamsize)comp.size());
			return ofs.good();
		}

		bool readSection(std::ifstream& ifs, size_t expectedRaw, std::vector<uint8_t>& raw)
		{
			uint64_t rawN = 0, compN = 0;
			ifs.read(reinterpret_cast<char*>(&rawN), 8);
			ifs.read(reinterpret_cast<char*>(&compN), 8);
			if (!ifs.good()) return false;
			if (rawN != expectedRaw) return false;
			if (rawN > (uint64_t)1 << 31) return false;
			if (compN > rawN + rawN / 8 + 65536) return false;
			std::vector<uint8_t> comp((size_t)compN);
			ifs.read(reinterpret_cast<char*>(comp.data()), (std::streamsize)comp.size());
			if (!ifs.good()) return false;
			return zstdDecompress(comp.data(), comp.size(), (size_t)rawN, raw);
		}

	}

	// ======================================================================
	// save
	// ======================================================================
	bool save(const fs::path& file, const CompactCacheData& data, const std::vector<uint8_t>& faiss_bytes)
	{
		try
		{
			// ---------- 校验 faiss ----------
			FaissIndex f;
			if (!f.parse(faiss_bytes)) return false;
			if (!f.verify(faiss_bytes)) return false;

			const size_t n = data.keypoints.size();
			if (n == 0 || n > 100000000ull) return false;
			if (data.descriptors.empty() || data.descriptors.type() != CV_8U || !data.descriptors.isContinuous())
				return false;
			const int cols = data.descriptors.cols;
			if (cols <= 0 || cols > 1024) return false;
			if ((size_t)data.descriptors.rows != n) return false;
			if (f.d != cols * 8 || f.code_size != cols) return false;
			if ((size_t)f.ntotal != n || f.levels.size() != n) return false;
			if (f.xb.size() != (size_t)cols * n) return false;
			if (std::memcmp(f.xb.data(), data.descriptors.data, f.xb.size()) != 0) return false;
			std::vector<uint8_t>().swap(f.xb);   // xb 与 cache.descriptors 相同，后续不再需要

			// ---------- 邻居分段 ----------
			SegmentLayout seg;
			if (!seg.build(f) || !seg.verify(f)) return false;
			if (seg.ids.size() > 0x7FFFFFFFull) return false;
			const uint64_t segCount = seg.seg_start.size();
			const uint64_t validCount = seg.ids.size();
			const uint64_t totalSlots = f.neighbors.size();
			std::vector<uint64_t>().swap(seg.seg_start);
			std::vector<int32_t>().swap(seg.seg_size);

			// ---------- id 位宽 ----------
			int idBits = 1;
			while (idBits < 31 && (uint64_t(1) << idBits) < n) ++idBits;
			if ((uint64_t(1) << idBits) < n) return false;
			std::vector<uint8_t> idsPacked;
			packIds(seg.ids, idBits, idsPacked);
			std::vector<int32_t>().swap(seg.ids);

			// ---------- keypoints ----------
			bool constant = true;
			{
				const auto& k0 = data.keypoints[0];
				for (const auto& kp : data.keypoints)
				{
					if (kp.size != k0.size || kp.angle != k0.angle ||
						kp.octave != k0.octave || kp.class_id != k0.class_id)
					{
						constant = false;
						break;
					}
				}
			}
			bool responseU8 = constant;
			if (responseU8)
			{
				for (const auto& kp : data.keypoints)
				{
					float v = kp.response;
					if (!(v >= 0.f && v <= 255.f) || v != std::floor(v))
					{
						responseU8 = false;
						break;
					}
				}
			}

			std::vector<uint8_t> kpRaw;
			const bool rawKeypoints = !(constant && responseU8);
			if (rawKeypoints)
			{
				kpRaw.resize(n * sizeof(cv::KeyPoint));
				std::memcpy(kpRaw.data(), data.keypoints.data(), kpRaw.size());
			}
			else
			{
				kpRaw.resize(n * 9); // 4 x + 4 y + 1 response
				for (size_t i = 0; i < n; ++i)
				{
					const cv::KeyPoint& kp = data.keypoints[i];
					const uint8_t* xb = reinterpret_cast<const uint8_t*>(&kp.pt.x);
					const uint8_t* yb = reinterpret_cast<const uint8_t*>(&kp.pt.y);
					for (int k = 0; k < 4; ++k)
					{
						kpRaw[(size_t)k * n + i] = xb[k];
						kpRaw[(size_t)(4 + k) * n + i] = yb[k];
					}
					kpRaw[(size_t)8 * n + i] = uint8_t(kp.response);
				}
			}

			// ---------- levels / LSH / 描述子 ----------
			std::vector<uint8_t> levelsRaw(f.levels.size() * 4);
			std::memcpy(levelsRaw.data(), f.levels.data(), levelsRaw.size());

			uint32_t flags = 0;
			if (rawKeypoints) flags |= kFlagKeypointsRaw;

			std::vector<int> lshOffsets, lshIndices;
			const bool lshDerived = deriveLsh(data.keypoints, data.map_origin, data.lsh_cell,
			                                  data.lsh_grid_dims.width, data.lsh_grid_dims.height,
			                                  lshOffsets, lshIndices);
			const bool lshMatches = lshDerived
				&& lshOffsets == data.lsh_cell_offsets
				&& lshIndices == data.lsh_kp_indices;
			if (!lshMatches)
			{
				if (!data.lsh_cell_offsets.empty() && !data.lsh_kp_indices.empty())
				{
					// 无法用相同规则重建（例如未来 float 行为变化）→ 原样存储 LSH 数组
					const size_t cells = (size_t)data.lsh_grid_dims.width * (size_t)data.lsh_grid_dims.height;
					if (cells == 0 || data.lsh_cell_offsets.size() != cells + 1 ||
						data.lsh_kp_indices.size() != n)
						return false;
					flags |= kFlagLshStored;
					lshOffsets = data.lsh_cell_offsets;
					lshIndices = data.lsh_kp_indices;
				}
				else if (!lshDerived)
				{
					return false;
				}
				// else: 原缓存没有 LSH 数组，直接使用推导结果（不置 flag）
			}

			// 描述子：D'[i] = D[i] XOR D[ref[i]]，ref < i，解码顺序确定
			std::vector<int32_t> refs;
			buildRefs(f, refs);
			// 原始图结构后续不再需要（已编码为 levels+kseg+ids）
			std::vector<int32_t>().swap(f.levels);
			std::vector<int32_t>().swap(f.neighbors);
			std::vector<uint64_t>().swap(f.offsets);
			const size_t descBytes = (size_t)n * cols;
			std::vector<uint8_t> descXor(descBytes);
			for (size_t i = 0; i < n; ++i)
			{
				const uint8_t* src = data.descriptors.data + i * (size_t)cols;
				uint8_t* dst = descXor.data() + i * (size_t)cols;
				if (i == 0) { std::memcpy(dst, src, cols); continue; }
				const uint8_t* refRow = data.descriptors.data + (size_t)refs[i] * cols;
				for (int c = 0; c < cols; ++c) dst[c] = src[c] ^ refRow[c];
			}
			std::vector<uint8_t> descT(descBytes);
			for (size_t i = 0; i < n; ++i)
			{
				const uint8_t* row = descXor.data() + i * (size_t)cols;
				for (int c = 0; c < cols; ++c) descT[(size_t)c * n + i] = row[c];
			}
			std::vector<uint8_t>().swap(descXor);

			// ---------- 元数据 ----------
			Meta m;
			m.bt = data.build_time;
			m.bv = data.build_version;
			m.bve = data.build_version_end;
			m.map_w = data.map_size.width; m.map_h = data.map_size.height;
			m.ox = data.map_origin.x; m.oy = data.map_origin.y;
			m.cw = data.lsh_cell.width; m.ch = data.lsh_cell.height;
			m.gw = data.lsh_grid_dims.width; m.gh = data.lsh_grid_dims.height;
			m.block_rects = data.block_rects;
			m.block_offsets = data.block_offsets;
			m.n = n;
			m.kp_size_bytes = uint32_t(sizeof(cv::KeyPoint));
			m.cols = cols;
			m.desc_type = data.descriptors.type();
			m.kp_size = data.keypoints[0].size;
			m.kp_angle = data.keypoints[0].angle;
			m.kp_octave = data.keypoints[0].octave;
			m.kp_class_id = data.keypoints[0].class_id;
			m.id_bits = uint8_t(idBits);
			m.seg_count = segCount;
			m.valid_count = validCount;
			m.total_slots = totalSlots;

			m.fd = f.d; m.fcs = f.code_size; m.fnt = f.ntotal; m.fit = f.is_trained; m.fmetric = f.metric;
			m.probas = f.assign_probas;
			m.cum = f.cum;
			m.ep = f.entry_point; m.ml = f.max_level; m.efc = f.efConstruction; m.efs = f.efSearch; m.ub = f.upper_beam;
			m.sd = f.sd; m.scs = f.scs; m.snt = f.snt; m.st = f.st; m.sm = f.sm;

			Writer metaW;
			m.write(metaW);
			if (metaW.buf.size() > (size_t)16 << 20) return false;

			// ---------- 写临时文件 ----------
			fs::path tmp = file;
			tmp += ".tmp";
			std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
			if (!ofs.is_open()) return false;

			ofs.write(kMagic, 8);
			uint32_t version = kFormatVersion;
			ofs.write(reinterpret_cast<const char*>(&version), 4);
			ofs.write(reinterpret_cast<const char*>(&flags), 4);
			uint64_t metaLen = metaW.buf.size();
			ofs.write(reinterpret_cast<const char*>(&metaLen), 8);
			ofs.write(reinterpret_cast<const char*>(metaW.buf.data()), (std::streamsize)metaW.buf.size());

			bool ok = writeSection(ofs, kpRaw, 19)
				&& writeSection(ofs, levelsRaw, 3)
				&& writeSection(ofs, seg.kseg, 3)
				&& writeSection(ofs, idsPacked, 1)
				&& writeSection(ofs, descT, 3);
			if (ok && (flags & kFlagLshStored))
			{
				std::vector<uint8_t> lshRaw((lshOffsets.size() + lshIndices.size()) * 4);
				std::memcpy(lshRaw.data(), lshOffsets.data(), lshOffsets.size() * 4);
				std::memcpy(lshRaw.data() + lshOffsets.size() * 4, lshIndices.data(), lshIndices.size() * 4);
				ok = writeSection(ofs, lshRaw, 3);
			}
			ofs.close();
			if (!ok || !ofs)
			{
				std::error_code ec;
				fs::remove(tmp, ec);
				return false;
			}

			std::error_code ec;
			fs::remove(file, ec);
			ec.clear();
			fs::rename(tmp, file, ec);
			if (ec)
			{
				std::error_code ec2;
				fs::remove(tmp, ec2);
				return false;
			}
			return true;
		}
		catch (...)
		{
			return false;
		}
	}

	// ======================================================================
	// load
	// ======================================================================
	bool load(const fs::path& file, CompactCacheData& out, std::vector<uint8_t>& faiss_bytes, bool version_only)
	{
		try
		{
			std::ifstream ifs(file, std::ios::binary);
			if (!ifs.is_open()) return false;

			char magic[8] = {};
			ifs.read(magic, 8);
			uint32_t version = 0, flags = 0;
			uint64_t metaLen = 0;
			ifs.read(reinterpret_cast<char*>(&version), 4);
			ifs.read(reinterpret_cast<char*>(&flags), 4);
			ifs.read(reinterpret_cast<char*>(&metaLen), 8);
			if (!ifs.good() || std::memcmp(magic, kMagic, 8) != 0) return false;
			if (version != kFormatVersion || metaLen < 16 || metaLen > (uint64_t)16 << 20) return false;

			std::vector<uint8_t> metaBuf((size_t)metaLen);
			ifs.read(reinterpret_cast<char*>(metaBuf.data()), (std::streamsize)metaBuf.size());
			if (!ifs.good()) return false;

			Reader mr(metaBuf.data(), metaBuf.size());
			Meta m;
			if (!m.read(mr) || mr.off != mr.n) return false;

			out.build_time = m.bt;
			out.build_version = m.bv;
			out.build_version_end = m.bve;

			if (version_only) return true;

			// ---------- 基本校验 ----------
			const size_t n = (size_t)m.n;
			if (n == 0 || n > 100000000ull) return false;
			if (m.cols <= 0 || m.cols > 1024 || m.desc_type != CV_8U) return false;
			if (m.fd != m.cols * 8 || m.fcs != m.cols || m.fnt != (int64_t)n) return false;
			if (m.cum.size() < 2 || m.cum[0] != 0) return false;
			for (size_t i = 1; i < m.cum.size(); ++i)
				if (m.cum[i] <= m.cum[i - 1]) return false;
			if ((uint64_t)m.cum.back() > (uint64_t)std::numeric_limits<int32_t>::max()) return false;
			if (m.id_bits < 1 || m.id_bits > 31) return false;
			if ((uint64_t(1) << m.id_bits) < n) return false;
			if (m.seg_count == 0 || m.seg_count > ((uint64_t)1 << 24)) return false;
			if (m.total_slots > (uint64_t)std::numeric_limits<int32_t>::max()) return false;
			if (m.valid_count > m.total_slots) return false;

			// ---------- 读取 section ----------
			std::vector<uint8_t> kpRaw, levelsRaw, ksegRaw, idsRaw, descTRaw, lshRaw;
			const size_t kpExpected = (flags & kFlagKeypointsRaw) ? n * sizeof(cv::KeyPoint) : n * 9;
			if (!readSection(ifs, kpExpected, kpRaw)) return false;
			if (!readSection(ifs, n * 4, levelsRaw)) return false;
			if (!readSection(ifs, (size_t)m.seg_count, ksegRaw)) return false;
			const size_t idsExpected = ((size_t)m.valid_count * m.id_bits + 7) / 8;
			if (!readSection(ifs, idsExpected, idsRaw)) return false;
			if (!readSection(ifs, n * (size_t)m.cols, descTRaw)) return false;
			uint64_t lshCells = 0;
			if (flags & kFlagLshStored)
			{
				if (m.gw <= 0 || m.gh <= 0) return false;
				lshCells = (uint64_t)m.gw * (uint64_t)m.gh;
				if (lshCells == 0 || lshCells > 100000000ull) return false;
				const size_t lshExpected = (size_t)(lshCells + 1 + n) * 4;
				if (!readSection(ifs, lshExpected, lshRaw)) return false;
			}

			// ---------- levels / offsets ----------
			std::vector<int32_t> levels(n);
			std::memcpy(levels.data(), levelsRaw.data(), n * 4);
			std::vector<uint8_t>().swap(levelsRaw);
			uint64_t totalSlots = 0;
			uint64_t segCount = 0;
			{
				const auto& cum = m.cum;
				for (size_t i = 0; i < n; ++i)
				{
					int32_t lv = levels[i];
					if (lv <= 0 || (size_t)lv >= cum.size()) return false;
					segCount += (size_t)lv;
					totalSlots += (uint64_t)cum[lv];
				}
			}
			if (segCount != m.seg_count || totalSlots != m.total_slots) return false;

			std::vector<uint64_t> offsets(n + 1, 0);
			for (size_t i = 0; i < n; ++i) offsets[i + 1] = offsets[i] + (uint64_t)m.cum[levels[i]];

			// ---------- keypoints ----------
			std::vector<cv::KeyPoint> kps(n);
			if (flags & kFlagKeypointsRaw)
			{
				if (m.kp_size_bytes != sizeof(cv::KeyPoint)) return false;
				std::memcpy(kps.data(), kpRaw.data(), n * sizeof(cv::KeyPoint));
			}
			else
			{
				for (size_t i = 0; i < n; ++i)
				{
					uint8_t xb[4], yb[4];
					for (int k = 0; k < 4; ++k)
					{
						xb[k] = kpRaw[(size_t)k * n + i];
						yb[k] = kpRaw[(size_t)(4 + k) * n + i];
					}
					float x, y;
					std::memcpy(&x, xb, 4);
					std::memcpy(&y, yb, 4);
					cv::KeyPoint kp;
					kp.pt.x = x; kp.pt.y = y;
					kp.size = m.kp_size;
					kp.angle = m.kp_angle;
					kp.response = float(kpRaw[(size_t)8 * n + i]);
					kp.octave = m.kp_octave;
					kp.class_id = m.kp_class_id;
					kps[i] = kp;
				}
			}
			std::vector<uint8_t>().swap(kpRaw);

			// ---------- 邻居 ID ----------
			std::vector<int32_t> ids;
			if (!unpackIds(idsRaw.data(), idsRaw.size(), (size_t)m.valid_count, m.id_bits, ids)) return false;
			std::vector<uint8_t>().swap(idsRaw);

			// ---------- 重建 neighbors ----------
			if (totalSlots > (uint64_t)std::numeric_limits<int32_t>::max()) return false;
			std::vector<int32_t> neighbors((size_t)totalSlots, -1);
			size_t ip = 0;
			size_t seg = 0;
			for (size_t i = 0; i < n; ++i)
			{
				uint64_t base = offsets[i];
				int32_t lv = levels[i];
				uint64_t within = 0;
				for (int32_t l = 0; l < lv; ++l)
				{
					int32_t sz = m.cum[l + 1] - m.cum[l];
					if (size_t(seg) >= ksegRaw.size()) return false;
					int cnt = ksegRaw[seg++];
					if (cnt < 0 || cnt > sz) return false;
					if (ip + (size_t)cnt > ids.size()) return false;
					for (int t = 0; t < cnt; ++t)
					{
						int32_t idv = ids[ip++];
						if (idv < 0 || (size_t)idv >= n) return false;
						neighbors[(size_t)(base + within + (uint64_t)t)] = idv;
					}
					within += (uint64_t)sz;
				}
			}
			if (seg != ksegRaw.size() || ip != ids.size()) return false;
			std::vector<uint8_t>().swap(ksegRaw);
			std::vector<int32_t>().swap(ids);

			// ---------- 描述子反 XOR ----------
			std::vector<uint8_t> descXor(n * (size_t)m.cols);
			for (size_t i = 0; i < n; ++i)
			{
				uint8_t* row = descXor.data() + i * (size_t)m.cols;
				for (int c = 0; c < m.cols; ++c) row[c] = descTRaw[(size_t)c * n + i];
			}
			std::vector<uint8_t>().swap(descTRaw);

			FaissIndex f;
			f.d = m.fd; f.code_size = m.fcs; f.ntotal = m.fnt;
			f.is_trained = m.fit; f.metric = m.fmetric;
			f.levels = levels;
			f.offsets = offsets;
			f.neighbors = std::move(neighbors);
			f.cum = m.cum;
			f.assign_probas = m.probas;
			f.entry_point = m.ep; f.max_level = m.ml;
			f.efConstruction = m.efc; f.efSearch = m.efs; f.upper_beam = m.ub;
			f.sd = m.sd; f.scs = m.scs; f.snt = m.snt; f.st = m.st; f.sm = m.sm;

			std::vector<int32_t> refs;
			buildRefs(f, refs);

			std::vector<uint8_t> desc(n * (size_t)m.cols);
			std::memcpy(desc.data(), descXor.data(), (size_t)m.cols);
			for (size_t i = 1; i < n; ++i)
			{
				const uint8_t* src = descXor.data() + i * (size_t)m.cols;
				uint8_t* dst = desc.data() + i * (size_t)m.cols;
				const uint8_t* refRow = desc.data() + (size_t)refs[i] * (size_t)m.cols;
				for (int c = 0; c < m.cols; ++c) dst[c] = src[c] ^ refRow[c];
			}
			std::vector<uint8_t>().swap(descXor);

			// ---------- LSH ----------
			std::vector<int> lshOffsets, lshIndices;
			if (flags & kFlagLshStored)
			{
				const size_t cells = (size_t)lshCells;
				lshOffsets.resize(cells + 1);
				lshIndices.resize(n);
				std::memcpy(lshOffsets.data(), lshRaw.data(), (cells + 1) * 4);
				std::memcpy(lshIndices.data(), lshRaw.data() + (cells + 1) * 4, n * 4);
				std::vector<uint8_t>().swap(lshRaw);
				if (lshOffsets[0] != 0 || lshOffsets.back() != (int)n) return false;
			}
			else
			{
				if (!deriveLsh(kps, { m.ox, m.oy }, { m.cw, m.ch }, m.gw, m.gh, lshOffsets, lshIndices))
					return false;
			}

			// ---------- 组装 ----------
			out.keypoints = std::move(kps);
			out.descriptors = cv::Mat((int)n, m.cols, CV_8U);
			std::memcpy(out.descriptors.data, desc.data(), desc.size());
			out.map_size = { m.map_w, m.map_h };
			out.map_origin = { m.ox, m.oy };
			out.lsh_cell = { m.cw, m.ch };
			out.lsh_grid_dims = { m.gw, m.gh };
			out.lsh_cell_offsets = std::move(lshOffsets);
			out.lsh_kp_indices = std::move(lshIndices);
			out.block_rects = m.block_rects;
			out.block_offsets = m.block_offsets;

			// ---------- 重建 faiss 字节 ----------
			f.xb = std::move(desc);
			if (!f.validate()) return false;
			return f.build(faiss_bytes);
		}
		catch (...)
		{
			return false;
		}
	}
}
