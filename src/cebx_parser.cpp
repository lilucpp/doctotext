#include "cebx_parser.h"

#include "xml_dom_utils.h"
#include "embedded_object_extractor.h"
#include "metadata.h"
#include "misc.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <stdint.h>
#include <zlib.h>

using namespace doctotext;
using namespace doctotext::xml_dom_utils;

namespace
{
	static const size_t kMaxCebxFileBytes = static_cast<size_t>(128) * 1024u * 1024u;
	static const size_t kMaxStreamBytes = static_cast<size_t>(64) * 1024u * 1024u;
	static const size_t kMaxTotalDecompressedBytes = static_cast<size_t>(256) * 1024u * 1024u;
	static const size_t kMaxXdaEntries = 256u;
	static const size_t kMaxXdaItems = 16384u;
	static const size_t kMaxBsgNodes = 16384u;
	static const int kMaxXmlDepth = 64;

	enum BsgNodeType : uint8_t
	{
		BSG_UNKNOWN = 0,
		BSG_ATTRIBUTE = 1,
		BSG_ELEMENT = 2,
		BSG_SEQUENCE = 3,
		BSG_CHOICE = 4,
		BSG_ALL = 5
	};

	uint16_t readU16LE(const unsigned char* p)
	{
		return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8u);
	}

	uint32_t readU32LE(const unsigned char* p)
	{
		return static_cast<uint32_t>(p[0]) |
		       (static_cast<uint32_t>(p[1]) << 8u) |
		       (static_cast<uint32_t>(p[2]) << 16u) |
		       (static_cast<uint32_t>(p[3]) << 24u);
	}

	int32_t readI32LE(const unsigned char* p)
	{
		uint32_t u = readU32LE(p);
		int32_t v = 0;
		std::memcpy(&v, &u, sizeof(v));
		return v;
	}

	uint64_t readU64LE(const unsigned char* p)
	{
		uint64_t lo = readU32LE(p);
		uint64_t hi = readU32LE(p + 4);
		return lo | (hi << 32u);
	}

	uint64_t readUIntBitsLE(const unsigned char* p, uint8_t bits_bytes)
	{
		if (bits_bytes == 2)
			return readU16LE(p);
		if (bits_bytes == 4)
			return readU32LE(p);
		if (bits_bytes == 8)
			return readU64LE(p);
		return 0;
	}

	double readF64LE(const unsigned char* p)
	{
		uint64_t u = readU64LE(p);
		double d = 0.0;
		std::memcpy(&d, &u, sizeof(d));
		return d;
	}

	std::string formatDoubleClassic(double d)
	{
		std::ostringstream oss;
		oss.imbue(std::locale::classic());
		oss.precision(12);
		oss << d;
		return oss.str();
	}

	void appendUtf8Cp(uint32_t cp, std::string& out)
	{
		if (cp <= 0x7Fu)
		{
			out.push_back(static_cast<char>(cp));
		}
		else if (cp <= 0x7FFu)
		{
			out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
		else if (cp <= 0xFFFFu)
		{
			out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
		else if (cp <= 0x10FFFFu)
		{
			out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
	}

	std::string utf16LeToUtf8(const unsigned char* p, size_t code_units)
	{
		std::string out;
		out.reserve(code_units * 2u);
		size_t i = 0;
		while (i < code_units)
		{
			uint16_t u1 = readU16LE(p + i * 2u);
			++i;
			uint32_t cp = u1;
			if (u1 >= 0xD800u && u1 <= 0xDBFFu && i < code_units)
			{
				uint16_t u2 = readU16LE(p + i * 2u);
				if (u2 >= 0xDC00u && u2 <= 0xDFFFu)
				{
					cp = 0x10000u + (((static_cast<uint32_t>(u1) - 0xD800u) << 10u) |
					                 (static_cast<uint32_t>(u2) - 0xDC00u));
					++i;
				}
				else
				{
					cp = 0xFFFDu;
				}
			}
			else if (u1 >= 0xDC00u && u1 <= 0xDFFFu)
			{
				cp = 0xFFFDu;
			}
			appendUtf8Cp(cp, out);
		}
		return out;
	}

	std::string normalizeTextEncodingToUtf8(const std::string& raw)
	{
		if (raw.size() >= 3 &&
		    static_cast<unsigned char>(raw[0]) == 0xEFu &&
		    static_cast<unsigned char>(raw[1]) == 0xBBu &&
		    static_cast<unsigned char>(raw[2]) == 0xBFu)
		{
			return raw.substr(3);
		}
		if (raw.size() >= 2)
		{
			unsigned char b0 = static_cast<unsigned char>(raw[0]);
			unsigned char b1 = static_cast<unsigned char>(raw[1]);
			if (b0 == 0xFFu && b1 == 0xFEu)
				return utf16LeToUtf8(reinterpret_cast<const unsigned char*>(raw.data() + 2), (raw.size() - 2u) / 2u);
		}
		return raw;
	}

	std::string toLowerAscii(const std::string& s)
	{
		std::string out = s;
		for (size_t i = 0; i < out.size(); ++i)
			out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
		return out;
	}

	bool endsWithIgnoreCase(const std::string& s, const char* suffix)
	{
		if (!suffix)
			return false;
		size_t slen = std::strlen(suffix);
		if (s.size() < slen)
			return false;
		return asciiEqualsIgnoreCase(s.c_str() + (s.size() - slen), suffix);
	}

	std::string normalizeVfsPath(const std::string& raw)
	{
		std::string norm = normalizeZipPath(raw);
		if (norm.empty())
			return "";
		std::vector<std::string> parts;
		size_t pos = 0;
		while (pos <= norm.size())
		{
			size_t slash = norm.find('/', pos);
			std::string seg = (slash == std::string::npos) ? norm.substr(pos) : norm.substr(pos, slash - pos);
			if (seg == "..")
			{
				if (parts.empty())
					return "";
				parts.pop_back();
			}
			else if (!seg.empty() && seg != ".")
			{
				parts.push_back(seg);
			}
			if (slash == std::string::npos)
				break;
			pos = slash + 1;
		}
		std::string res;
		for (size_t i = 0; i < parts.size(); ++i)
		{
			if (i > 0)
				res += '/';
			res += parts[i];
		}
		return res;
	}

	bool zlibInflateBounded(const unsigned char* src, size_t src_len, size_t max_out, std::string& out)
	{
		out.clear();
		if (!src || src_len == 0)
			return false;
		z_stream zs;
		std::memset(&zs, 0, sizeof(zs));
		if (inflateInit(&zs) != Z_OK)
			return false;
		zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
		zs.avail_in = static_cast<uInt>(src_len);

		unsigned char chunk[32768];
		int ret = Z_OK;
		do
		{
			zs.next_out = chunk;
			zs.avail_out = sizeof(chunk);
			ret = inflate(&zs, Z_NO_FLUSH);
			if (ret != Z_OK && ret != Z_STREAM_END)
			{
				inflateEnd(&zs);
				out.clear();
				return false;
			}
			size_t produced = sizeof(chunk) - zs.avail_out;
			if (produced > max_out || out.size() > max_out - produced)
			{
				inflateEnd(&zs);
				out.clear();
				return false;
			}
			out.append(reinterpret_cast<const char*>(chunk), produced);
		} while (ret != Z_STREAM_END);

		inflateEnd(&zs);
		return true;
	}

	bool looksLikeXdaHeader(const unsigned char* buf, size_t len)
	{
		if (!buf || len < 24)
			return false;
		if (std::memcmp(buf, "@XDA", 4) != 0)
			return false;
		// Byte 4..13 are zero-padded in '@XDA' RightsInfo
		if (buf[4] != 0)
			return false;
		uint8_t major = buf[14];
		uint8_t bits_param = buf[21];
		if (major == 0 || major > 4)
			return false;
		if (bits_param != 0 && bits_param != 2 && bits_param != 4 && bits_param != 8)
			return false;
		uint8_t bits = (bits_param == 0) ? 4 : bits_param;
		if (len < static_cast<size_t>(22u + bits))
			return false;
		uint64_t first_entry = readUIntBitsLE(buf + 22, bits);
		return first_entry >= static_cast<uint64_t>(22u + bits);
	}

	// --- XDA Virtual File System Loader (CEBX Spec Ch.3) ---
	bool loadXdaVfs(
		const unsigned char* data,
		size_t size,
		std::map<std::string, std::string>& out_vfs,
		bool& out_encrypted)
	{
		out_vfs.clear();
		out_encrypted = false;
		if (!looksLikeXdaHeader(data, size))
			return false;

		uint8_t bits = (data[21] == 0) ? 4 : data[21];
		uint64_t off = readUIntBitsLE(data + 22, bits);
		std::set<uint64_t> visited_entries;
		size_t total_decompressed = 0;
		size_t entries_seen = 0;

		while (off != 0)
		{
			if (++entries_seen > kMaxXdaEntries || !visited_entries.insert(off).second)
				return false;
			const size_t entry_hdr_min = static_cast<size_t>(8u + 2u * bits + 1u + 16u + 4u);
			if (off > size || size - off < entry_hdr_min)
				return false;
			const unsigned char* ep = data + off;
			if (std::memcmp(ep, "C.En", 4) != 0)
				return false;
			uint32_t entry_len = readU32LE(ep + 4);
			if (entry_len < entry_hdr_min || entry_len > size - off)
				return false;

			uint64_t bs_off = readUIntBitsLE(ep + 8, bits);
			uint64_t next_off = readUIntBitsLE(ep + 8 + bits, bits);
			const size_t comp_idx = static_cast<size_t>(8u + 2u * bits);
			uint8_t compress_flags = ep[comp_idx];
			uint32_t nt_len = readU32LE(ep + comp_idx + 17);
			const size_t nt_rel = comp_idx + 21u;
			if (nt_rel > entry_len || nt_len > entry_len - nt_rel)
				return false;

			std::string nt_raw;
			if (compress_flags & 0x01u)
			{
				if (!zlibInflateBounded(ep + nt_rel, nt_len, kMaxStreamBytes, nt_raw))
					return false;
			}
			else
			{
				nt_raw.assign(reinterpret_cast<const char*>(ep + nt_rel), nt_len);
			}

			const size_t il_rel = nt_rel + nt_len;
			const size_t il_comp_len = entry_len - il_rel;
			std::string il_raw;
			if (compress_flags & 0x02u)
			{
				if (!zlibInflateBounded(ep + il_rel, il_comp_len, kMaxStreamBytes, il_raw))
					return false;
			}
			else
			{
				il_raw.assign(reinterpret_cast<const char*>(ep + il_rel), il_comp_len);
			}

			// Parse NameTable (Table 3.1-4)
			if (nt_raw.size() < 4)
				return false;
			const unsigned char* ntp = reinterpret_cast<const unsigned char*>(nt_raw.data());
			uint32_t name_count = readU32LE(ntp);
			if (name_count > kMaxXdaItems)
				return false;
			size_t np = 4;
			std::map<std::string, std::string> name_map;
			for (uint32_t i = 0; i < name_count; ++i)
			{
				if (np + 16u > nt_raw.size())
					return false;
				std::string nv(nt_raw, np, 16u);
				np += 16u;
				size_t z = nt_raw.find('\0', np);
				if (z == std::string::npos)
					return false;
				std::string vpath = normalizeVfsPath(nt_raw.substr(np, z - np));
				np = z + 1u;
				if (!vpath.empty())
					name_map[nv] = vpath;
			}

			// Parse ItemList (Table 3.1-5)
			const unsigned char* ilp = reinterpret_cast<const unsigned char*>(il_raw.data());
			const size_t item_rec_len = static_cast<size_t>(1u + bits + 16u);
			size_t ip = 0;
			while (ip + item_rec_len <= il_raw.size())
			{
				uint8_t op = ilp[ip] & 0x0Fu;
				uint64_t item_off = readUIntBitsLE(ilp + ip + 1, bits);
				std::string nv(il_raw, ip + 1u + bits, 16u);
				ip += item_rec_len;
				if (op == 0x0Fu)
					break;

				std::map<std::string, std::string>::const_iterator it_name = name_map.find(nv);
				if (it_name == name_map.end())
					continue;
				const std::string& vpath = it_name->second;
				if (op == 0x04u)
				{
					out_vfs.erase(vpath);
					continue;
				}
				if (op != 0x01u && op != 0x02u && op != 0x03u)
					continue;

				if (bs_off > size || item_off > size - bs_off)
					return false;
				size_t fs_pos = static_cast<size_t>(bs_off + item_off);
				if (fs_pos + 1u + bits >= size)
					return false;
				uint64_t fs_len = readUIntBitsLE(data + fs_pos + 1u, bits);
				size_t ecs_pos = fs_pos + 1u + bits;
				uint8_t ecs[8];
				size_t ecs_count = 0;
				bool found_end = false;
				while (ecs_pos < size && ecs_count < 8u)
				{
					uint8_t b = data[ecs_pos++];
					if (b == 0xFFu)
					{
						found_end = true;
						break;
					}
					if (b == 0x00u)
						return false;
					if (b == 0x80u)
						out_encrypted = true;
					ecs[ecs_count++] = b;
				}
				if (!found_end || fs_len > size - ecs_pos)
					return false;

				if (out_encrypted)
					continue;

				std::string payload(reinterpret_cast<const char*>(data + ecs_pos), static_cast<size_t>(fs_len));
				for (size_t k = ecs_count; k > 0; --k)
				{
					uint8_t alg = ecs[k - 1u];
					if (alg == 0x02u)
					{
						std::string inflated;
						if (!zlibInflateBounded(
							    reinterpret_cast<const unsigned char*>(payload.data()),
							    payload.size(),
							    kMaxStreamBytes,
							    inflated))
						{
							return false;
						}
						payload.swap(inflated);
					}
				}

				if (payload.size() > kMaxTotalDecompressedBytes ||
				    total_decompressed > kMaxTotalDecompressedBytes - payload.size())
				{
					return false;
				}
				total_decompressed += payload.size();

				if (op == 0x02u)
				{
					std::map<std::string, std::string>::iterator vit = out_vfs.find(vpath);
					if (vit != out_vfs.end())
						vit->second += payload;
					else
						out_vfs.insert(std::make_pair(vpath, payload));
				}
				else
				{
					out_vfs[vpath] = payload;
				}
			}

			off = next_off;
		}
		return !out_vfs.empty() || out_encrypted;
	}

	// --- BSG Schema & SXC Binary XML Decoder (CEBX Spec Appendix C) ---
	struct BsgNode
	{
		BsgNodeType type;
		std::string name;
		uint8_t data_type;
		int32_t min_occurs;
		int32_t max_occurs;
		bool attr_required;
		bool mixed;
		std::vector<uint32_t> attrs;
		std::vector<uint32_t> children;

		BsgNode()
			: type(BSG_UNKNOWN),
			  data_type(4),
			  min_occurs(0),
			  max_occurs(0),
			  attr_required(false),
			  mixed(false)
		{
		}
	};

	struct BsgSchema
	{
		std::vector<BsgNode> nodes;
		std::vector<uint32_t> root_elements;
	};

	bool parseBsgSchema(const std::string& raw, BsgSchema& out)
	{
		out.nodes.clear();
		out.root_elements.clear();
		if (raw.size() < 42 || std::memcmp(raw.data(), "@CEBX", 5) != 0)
			return false;
		const unsigned char* d = reinterpret_cast<const unsigned char*>(raw.data());
		uint32_t node_count = readU32LE(d + 38);
		if (node_count == 0 || node_count > kMaxBsgNodes)
			return false;
		out.nodes.resize(node_count);

		size_t p = 42;
		for (uint32_t i = 0; i < node_count; ++i)
		{
			if (p >= raw.size())
				return false;
			BsgNode& node = out.nodes[i];
			node.type = static_cast<BsgNodeType>(d[p++]);
			if (node.type == BSG_ATTRIBUTE || node.type == BSG_ELEMENT)
			{
				if (p + 4 > raw.size())
					return false;
				uint32_t nchars = readU32LE(d + p);
				p += 4;
				if (nchars > (raw.size() - p) / 2u)
					return false;
				node.name = utf16LeToUtf8(d + p, nchars);
				p += static_cast<size_t>(nchars) * 2u;
				if (p >= raw.size())
					return false;
				node.data_type = d[p++];
			}
			if (node.type != BSG_ATTRIBUTE)
			{
				if (p + 8 > raw.size())
					return false;
				node.min_occurs = readI32LE(d + p);
				node.max_occurs = readI32LE(d + p + 4);
				p += 8;
			}
			else
			{
				if (p >= raw.size())
					return false;
				node.attr_required = (d[p++] != 0);
			}
			if (node.type == BSG_ELEMENT)
			{
				if (p >= raw.size())
					return false;
				node.mixed = (d[p++] != 0);
				if (p + 4 > raw.size())
					return false;
				uint32_t acnt = readU32LE(d + p);
				p += 4;
				if (acnt > (raw.size() - p) / 4u)
					return false;
				node.attrs.resize(acnt);
				for (uint32_t a = 0; a < acnt; ++a)
				{
					uint32_t ref = readU32LE(d + p);
					p += 4;
					if (ref >= node_count)
						return false;
					node.attrs[a] = ref;
				}
			}
			if (node.type != BSG_ATTRIBUTE)
			{
				if (p + 4 > raw.size())
					return false;
				uint32_t ccnt = readU32LE(d + p);
				p += 4;
				if (ccnt > (raw.size() - p) / 4u)
					return false;
				node.children.resize(ccnt);
				for (uint32_t c = 0; c < ccnt; ++c)
				{
					uint32_t ref = readU32LE(d + p);
					p += 4;
					if (ref >= node_count)
						return false;
					node.children[c] = ref;
				}
			}
		}
		if (p + 4 > raw.size())
			return false;
		uint32_t ecnt = readU32LE(d + p);
		p += 4;
		if (ecnt == 0 || ecnt > (raw.size() - p) / 4u)
			return false;
		out.root_elements.resize(ecnt);
		for (uint32_t e = 0; e < ecnt; ++e)
		{
			uint32_t ref = readU32LE(d + p);
			p += 4;
			if (ref >= node_count)
				return false;
			out.root_elements[e] = ref;
		}
		return true;
	}

	struct SxcStreamReader
	{
		const unsigned char* data;
		size_t size;
		size_t pos;

		SxcStreamReader(const unsigned char* d, size_t s) : data(d), size(s), pos(0) {}

		bool readVarInt(uint32_t& out)
		{
			if (pos >= size)
				return false;
			uint8_t b0 = data[pos++];
			if ((b0 & 0x80u) == 0u)
			{
				out = b0 & 0x7Fu;
				return true;
			}
			if ((b0 & 0xC0u) == 0x80u)
			{
				if (pos >= size)
					return false;
				uint8_t b1 = data[pos++];
				out = (static_cast<uint32_t>(b0 & 0x3Fu) << 8u) | b1;
				return true;
			}
			if ((b0 & 0xE0u) == 0xC0u)
			{
				if (pos + 2 > size)
					return false;
				uint8_t b1 = data[pos++];
				uint8_t b2 = data[pos++];
				out = (static_cast<uint32_t>(b0 & 0x1Fu) << 16u) | (static_cast<uint32_t>(b1) << 8u) | b2;
				return true;
			}
			if ((b0 & 0xF0u) == 0xE0u)
			{
				if (pos + 3 > size)
					return false;
				uint8_t b1 = data[pos++];
				uint8_t b2 = data[pos++];
				uint8_t b3 = data[pos++];
				out = (static_cast<uint32_t>(b0 & 0x0Fu) << 24u) |
				      (static_cast<uint32_t>(b1) << 16u) |
				      (static_cast<uint32_t>(b2) << 8u) | b3;
				return true;
			}
			return false;
		}

		bool readPresentBits(size_t opt_count, std::vector<uint8_t>& out_bits)
		{
			out_bits.clear();
			if (opt_count == 0)
				return true;
			size_t nbytes = (opt_count + 7u) / 8u;
			if (pos + nbytes > size)
				return false;
			out_bits.reserve(opt_count);
			for (size_t i = 0; i < nbytes; ++i)
			{
				uint8_t b = data[pos++];
				for (int bit = 7; bit >= 0 && out_bits.size() < opt_count; --bit)
					out_bits.push_back((b >> bit) & 1u);
			}
			return out_bits.size() == opt_count;
		}
	};

	struct SxcContainerCursor
	{
		size_t buf_idx;
		size_t offset;
		size_t end;
		SxcContainerCursor() : buf_idx(0), offset(0), end(0) {}
		SxcContainerCursor(size_t idx, size_t off, size_t e) : buf_idx(idx), offset(off), end(e) {}
	};

	class SxcDomBuilder
	{
		public:
			SxcDomBuilder(
				const BsgSchema& schema,
				const std::string& struct_data,
				std::vector<std::string>& dc_buffers,
				const std::map<uint32_t, SxcContainerCursor>& dc_map)
				: m_schema(schema),
				  m_sr(reinterpret_cast<const unsigned char*>(struct_data.data()), struct_data.size()),
				  m_dc_buffers(dc_buffers),
				  m_dc_map(dc_map)
			{
			}

			bool decode(xmlDocPtr doc, const std::vector<uint32_t>& root_order)
			{
				if (!doc || root_order.empty())
					return false;
				uint32_t root_nid = root_order[0];
				if (root_order.size() > 1)
				{
					uint32_t choice = 0;
					if (!m_sr.readVarInt(choice) || choice == 0 || choice > root_order.size())
						return false;
					root_nid = root_order[choice - 1u];
				}
				xmlNodePtr root_node = decodeElement(root_nid, 0);
				if (!root_node)
					return false;
				xmlDocSetRootElement(doc, root_node);
				return m_sr.pos == m_sr.size;
			}

		private:
			const BsgSchema& m_schema;
			SxcStreamReader m_sr;
			std::vector<std::string>& m_dc_buffers;
			std::map<uint32_t, SxcContainerCursor> m_dc_map;

			bool popValue(uint32_t nid, std::string& out_val)
			{
				if (nid >= m_schema.nodes.size())
					return false;
				std::map<uint32_t, SxcContainerCursor>::iterator it = m_dc_map.find(nid);
				if (it == m_dc_map.end())
					return false;
				SxcContainerCursor& cur = it->second;
				const std::string& buf = m_dc_buffers[cur.buf_idx];
				const unsigned char* p = reinterpret_cast<const unsigned char*>(buf.data());
				uint8_t dt = m_schema.nodes[nid].data_type;
				if (dt == 0u)
				{
					if (cur.offset + 1u > cur.end)
						return false;
					out_val = (p[cur.offset] != 0) ? "true" : "false";
					cur.offset += 1u;
					return true;
				}
				if (dt == 1u)
				{
					if (cur.offset + 4u > cur.end)
						return false;
					int32_t v = readI32LE(p + cur.offset);
					cur.offset += 4u;
					out_val = std::to_string(v);
					return true;
				}
				if (dt == 2u || dt == 3u)
				{
					if (cur.offset + 8u > cur.end)
						return false;
					double v = readF64LE(p + cur.offset);
					cur.offset += 8u;
					out_val = formatDoubleClassic(v);
					return true;
				}
				size_t z = cur.offset;
				while (z < cur.end && buf[z] != '\0')
					++z;
				out_val.assign(buf, cur.offset, z - cur.offset);
				cur.offset = (z < cur.end) ? (z + 1u) : cur.end;
				return true;
			}

			bool decodeChild(uint32_t cid, xmlNodePtr parent, int depth)
			{
				if (depth > kMaxXmlDepth || cid >= m_schema.nodes.size())
					return false;
				const BsgNode& n = m_schema.nodes[cid];
				uint32_t cnt = 1;
				if (n.min_occurs != n.max_occurs && (n.max_occurs == -1 || n.max_occurs > 1))
				{
					if (!m_sr.readVarInt(cnt) || cnt > 2000000u)
						return false;
				}
				for (uint32_t i = 0; i < cnt; ++i)
				{
					if (n.type == BSG_ELEMENT)
					{
						xmlNodePtr ch = decodeElement(cid, depth + 1);
						if (!ch)
							return false;
						xmlAddChild(parent, ch);
					}
					else if (n.type == BSG_SEQUENCE)
					{
						if (!decodeSequence(cid, parent, depth + 1))
							return false;
					}
					else if (n.type == BSG_CHOICE)
					{
						if (!decodeChoice(cid, parent, depth + 1))
							return false;
					}
					else if (n.type == BSG_ALL)
					{
						if (!decodeAll(cid, parent, depth + 1))
							return false;
					}
					else
					{
						return false;
					}
				}
				return true;
			}

			bool decodeSequence(uint32_t nid, xmlNodePtr parent, int depth)
			{
				if (depth > kMaxXmlDepth)
					return false;
				const BsgNode& n = m_schema.nodes[nid];
				size_t opt_cnt = 0;
				for (size_t i = 0; i < n.children.size(); ++i)
				{
					if (m_schema.nodes[n.children[i]].min_occurs == 0)
						++opt_cnt;
				}
				std::vector<uint8_t> pres;
				if (!m_sr.readPresentBits(opt_cnt, pres))
					return false;
				size_t p_idx = 0;
				for (size_t i = 0; i < n.children.size(); ++i)
				{
					uint32_t cid = n.children[i];
					if (m_schema.nodes[cid].min_occurs == 0)
					{
						if (!pres[p_idx++])
							continue;
					}
					if (!decodeChild(cid, parent, depth + 1))
						return false;
				}
				return true;
			}

			bool decodeChoice(uint32_t nid, xmlNodePtr parent, int depth)
			{
				if (depth > kMaxXmlDepth)
					return false;
				const std::vector<uint32_t>& ch = m_schema.nodes[nid].children;
				if (ch.empty())
					return true;
				bool all_opt = true;
				for (size_t i = 0; i < ch.size(); ++i)
				{
					if (m_schema.nodes[ch[i]].min_occurs != 0)
					{
						all_opt = false;
						break;
					}
				}
				if (ch.size() > 1 || all_opt)
				{
					uint32_t idx = 0;
					if (!m_sr.readVarInt(idx))
						return false;
					if (idx == 0)
						return true;
					if (idx > ch.size())
						return false;
					return decodeChild(ch[idx - 1u], parent, depth + 1);
				}
				return decodeChild(ch[0], parent, depth + 1);
			}

			bool decodeAll(uint32_t nid, xmlNodePtr parent, int depth)
			{
				if (depth > kMaxXmlDepth)
					return false;
				const std::vector<uint32_t>& ch = m_schema.nodes[nid].children;
				bool has_opt = false;
				for (size_t i = 0; i < ch.size(); ++i)
				{
					if (m_schema.nodes[ch[i]].min_occurs == 0)
					{
						has_opt = true;
						break;
					}
				}
				uint32_t cnt = static_cast<uint32_t>(ch.size());
				if (has_opt)
				{
					if (!m_sr.readVarInt(cnt))
						return false;
				}
				for (uint32_t i = 0; i < cnt; ++i)
				{
					uint32_t idx = 0;
					if (!m_sr.readVarInt(idx) || idx == 0 || idx > ch.size())
						return false;
					if (!decodeChild(ch[idx - 1u], parent, depth + 1))
						return false;
				}
				return true;
			}

			xmlNodePtr decodeElement(uint32_t nid, int depth)
			{
				if (depth > kMaxXmlDepth || nid >= m_schema.nodes.size())
					return NULL;
				const BsgNode& n = m_schema.nodes[nid];
				size_t opt_attrs = 0;
				for (size_t i = 0; i < n.attrs.size(); ++i)
				{
					if (!m_schema.nodes[n.attrs[i]].attr_required)
						++opt_attrs;
				}
				size_t opt_children = 0;
				for (size_t i = 0; i < n.children.size(); ++i)
				{
					if (m_schema.nodes[n.children[i]].min_occurs == 0)
						++opt_children;
				}
				std::vector<uint8_t> pres;
				if (!m_sr.readPresentBits(opt_attrs + opt_children, pres))
					return NULL;

				xmlNodePtr elem = xmlNewNode(NULL, BAD_CAST n.name.c_str());
				if (!elem)
					return NULL;

				size_t pa_idx = 0;
				for (size_t i = 0; i < n.attrs.size(); ++i)
				{
					uint32_t aid = n.attrs[i];
					if (!m_schema.nodes[aid].attr_required)
					{
						if (!pres[pa_idx++])
							continue;
					}
					std::string aval;
					if (!popValue(aid, aval))
					{
						xmlFreeNode(elem);
						return NULL;
					}
					xmlNewProp(elem, BAD_CAST m_schema.nodes[aid].name.c_str(), BAD_CAST aval.c_str());
				}

				if (n.children.empty() || n.mixed)
				{
					std::map<uint32_t, SxcContainerCursor>::const_iterator dit = m_dc_map.find(nid);
					if (dit != m_dc_map.end() && dit->second.offset < dit->second.end)
					{
						std::string txt;
						if (!popValue(nid, txt))
						{
							xmlFreeNode(elem);
							return NULL;
						}
						if (!txt.empty())
							xmlNodeAddContent(elem, BAD_CAST txt.c_str());
					}
				}

				size_t pc_idx = opt_attrs;
				for (size_t i = 0; i < n.children.size(); ++i)
				{
					uint32_t cid = n.children[i];
					if (m_schema.nodes[cid].min_occurs == 0)
					{
						if (!pres[pc_idx++])
							continue;
					}
					if (!decodeChild(cid, elem, depth + 1))
					{
						xmlFreeNode(elem);
						return NULL;
					}
				}
				return elem;
			}
	};

	struct RootNameOrderCmp
	{
		const BsgSchema& schema;
		bool custom_tags_last;
		RootNameOrderCmp(const BsgSchema& s, bool ctl) : schema(s), custom_tags_last(ctl) {}
		bool operator()(uint32_t a, uint32_t b) const
		{
			const std::string& na = schema.nodes[a].name;
			const std::string& nb = schema.nodes[b].name;
			if (custom_tags_last)
			{
				bool ca = (na == "CustomTags");
				bool cb = (nb == "CustomTags");
				if (ca != cb)
					return !ca;
			}
			return na < nb;
		}
	};

	xmlDocPtr decodeSxcToXmlDoc(const std::string& sxc, const BsgSchema& schema, bool manage_xml_parser)
	{
		if (sxc.size() < 27 || std::memcmp(sxc.data(), "??SXC", 5) != 0)
			return NULL;
		XmlStream::ensureXmlParserInitialized(manage_xml_parser);
		const unsigned char* d = reinterpret_cast<const unsigned char*>(sxc.data());
		uint8_t flags = d[26];
		size_t p = 27;

		uint32_t struct_off = 0, struct_len = 0;
		uint32_t dc_off = 0, dc_len = 0;
		uint32_t dm_off = 0, dm_len = 0;

		const uint8_t bits_order[4] = {3, 2, 1, 0};
		for (int i = 0; i < 4; ++i)
		{
			uint8_t bit = bits_order[i];
			if (flags & (1u << bit))
			{
				if (p + 8u > sxc.size())
					return NULL;
				uint32_t o = readU32LE(d + p);
				uint32_t l = readU32LE(d + p + 4);
				p += 8u;
				if (o > sxc.size() || l > sxc.size() - o)
					return NULL;
				if (bit == 1u)
				{
					struct_off = o;
					struct_len = l;
				}
				else if (bit == 0u)
				{
					dc_off = o;
					dc_len = l;
				}
			}
		}
		if (flags & 0x01u)
		{
			if (p + 8u > sxc.size())
				return NULL;
			dm_off = readU32LE(d + p);
			dm_len = readU32LE(d + p + 4);
			if (dm_off > sxc.size() || dm_len > sxc.size() - dm_off)
				return NULL;
		}
		if (struct_len == 0)
			return NULL;

		std::string struct_data;
		if (!zlibInflateBounded(d + struct_off, struct_len, kMaxStreamBytes, struct_data))
			return NULL;

		std::vector<std::string> dc_buffers;
		std::map<uint32_t, SxcContainerCursor> dc_map;
		if (flags & 0x01u)
		{
			if (dm_len < 2u)
				return NULL;
			uint8_t dm_encoded = d[dm_off];
			uint8_t dm_comp = d[dm_off + 1u];
			std::string dm_body;
			if (dm_comp != 0)
			{
				if (!zlibInflateBounded(d + dm_off + 2u, dm_len - 2u, kMaxStreamBytes, dm_body))
					return NULL;
			}
			else
			{
				dm_body.assign(reinterpret_cast<const char*>(d + dm_off + 2u), dm_len - 2u);
			}

			SxcStreamReader dmr(reinterpret_cast<const unsigned char*>(dm_body.data()), dm_body.size());
			auto read_dm_val = [&](uint32_t& v) -> bool {
				if (dm_encoded != 0)
					return dmr.readVarInt(v);
				if (dmr.pos + 4u > dmr.size)
					return false;
				v = readU32LE(dmr.data + dmr.pos);
				dmr.pos += 4u;
				return true;
			};

			uint32_t uncombined_cnt = 0, combined_cnt = 0;
			if (!read_dm_val(uncombined_cnt) || !read_dm_val(combined_cnt))
				return NULL;

			size_t cur_dc = dc_off;
			size_t dc_end = dc_off + dc_len;
			for (uint32_t i = 0; i < uncombined_cnt; ++i)
			{
				uint32_t nid = 0, clen = 0;
				if (!read_dm_val(nid) || !read_dm_val(clen))
					return NULL;
				if (cur_dc > dc_end || clen > dc_end - cur_dc)
					return NULL;
				std::string raw_dc;
				if (!zlibInflateBounded(d + cur_dc, clen, kMaxStreamBytes, raw_dc))
					return NULL;
				cur_dc += clen;
				size_t idx = dc_buffers.size();
				size_t rlen = raw_dc.size();
				dc_buffers.push_back(std::string());
				dc_buffers.back().swap(raw_dc);
				dc_map[nid] = SxcContainerCursor(idx, 0, rlen);
			}
			for (uint32_t i = 0; i < combined_cnt; ++i)
			{
				uint32_t sub_cnt = 0, clen = 0;
				if (!read_dm_val(sub_cnt) || !read_dm_val(clen))
					return NULL;
				if (cur_dc > dc_end || clen > dc_end - cur_dc)
					return NULL;
				std::string raw_combo;
				if (!zlibInflateBounded(d + cur_dc, clen, kMaxStreamBytes, raw_combo))
					return NULL;
				cur_dc += clen;
				size_t idx = dc_buffers.size();
				size_t combo_len = raw_combo.size();
				dc_buffers.push_back(std::string());
				dc_buffers.back().swap(raw_combo);
				size_t sub_off = 0;
				for (uint32_t s = 0; s < sub_cnt; ++s)
				{
					uint32_t nid = 0, rlen = 0;
					if (!read_dm_val(nid) || !read_dm_val(rlen))
						return NULL;
					if (sub_off > combo_len || rlen > combo_len - sub_off)
						return NULL;
					dc_map[nid] = SxcContainerCursor(idx, sub_off, sub_off + rlen);
					sub_off += rlen;
				}
			}
		}

		for (int pass = 0; pass < 2; ++pass)
		{
			std::vector<uint32_t> roots = schema.root_elements;
			std::sort(roots.begin(), roots.end(), RootNameOrderCmp(schema, pass == 0));
			XmlDocGuard doc(xmlNewDoc(BAD_CAST "1.0"));
			if (!doc.doc)
				return NULL;
			SxcDomBuilder builder(schema, struct_data, dc_buffers, dc_map);
			if (builder.decode(doc.doc, roots))
			{
				xmlDocPtr res = doc.doc;
				doc.doc = NULL;
				return res;
			}
		}
		return NULL;
	}

	// --- IFC Image File Cluster (Appendix B) -> BMP helper ---
	bool wrapPixelsAsBmp(
		uint16_t w,
		uint16_t h,
		uint8_t bit_mode,
		const unsigned char* px_data,
		size_t px_len,
		std::string& out_bmp)
	{
		if (w < 16 || h < 16 || !px_data)
			return false;
		if (bit_mode != 0 && bit_mode != 1 && bit_mode != 2)
			return false;
		uint16_t bpp = (bit_mode == 0) ? 24 : ((bit_mode == 1) ? 8 : 1);
		uint32_t row_bytes = ((static_cast<uint32_t>(w) * bpp + 31u) / 32u) * 4u;
		uint64_t expected_px = static_cast<uint64_t>(row_bytes) * h;
		if (px_len < expected_px || expected_px > kMaxDocumentImageBytes)
			return false;

		uint32_t pal_entries = (bit_mode == 0) ? 0u : (1u << bpp);
		uint32_t pal_bytes = pal_entries * 4u;
		uint32_t off_bits = 14u + 40u + pal_bytes;
		uint32_t file_size = off_bits + static_cast<uint32_t>(expected_px);
		out_bmp.assign(file_size, '\0');
		unsigned char* dst = reinterpret_cast<unsigned char*>(&out_bmp[0]);

		auto put16 = [](unsigned char* p, uint16_t v) {
			p[0] = static_cast<unsigned char>(v & 0xFFu);
			p[1] = static_cast<unsigned char>((v >> 8u) & 0xFFu);
		};
		auto put32 = [](unsigned char* p, uint32_t v) {
			p[0] = static_cast<unsigned char>(v & 0xFFu);
			p[1] = static_cast<unsigned char>((v >> 8u) & 0xFFu);
			p[2] = static_cast<unsigned char>((v >> 16u) & 0xFFu);
			p[3] = static_cast<unsigned char>((v >> 24u) & 0xFFu);
		};

		dst[0] = 'B';
		dst[1] = 'M';
		put32(dst + 2, file_size);
		put32(dst + 10, off_bits);
		put32(dst + 14, 40u);
		put32(dst + 18, static_cast<uint32_t>(w));
		put32(dst + 22, static_cast<uint32_t>(h));
		put16(dst + 26, 1u);
		put16(dst + 28, bpp);
		put32(dst + 34, static_cast<uint32_t>(expected_px));
		if (bit_mode == 1)
		{
			for (uint32_t i = 0; i < 256u; ++i)
			{
				dst[54 + i * 4u + 0] = static_cast<unsigned char>(i);
				dst[54 + i * 4u + 1] = static_cast<unsigned char>(i);
				dst[54 + i * 4u + 2] = static_cast<unsigned char>(i);
			}
		}
		else if (bit_mode == 2)
		{
			dst[54 + 4] = 0xFFu;
			dst[54 + 5] = 0xFFu;
			dst[54 + 6] = 0xFFu;
		}
		std::memcpy(dst + off_bits, px_data, static_cast<size_t>(expected_px));
		return true;
	}

	// --- Page Text & Coordinate Reconstruction Helpers ---
	struct CebxGlyphFrag
	{
		double x;
		double y;
		size_t seq;
		std::string text;
	};

	struct CebxVisualLine
	{
		double anchor_y;
		std::vector<CebxGlyphFrag> frags;
	};

	double parseDoubleOr(const std::string& raw, double fallback)
	{
		if (raw.empty())
			return fallback;
		char* endp = NULL;
		double v = std::strtod(raw.c_str(), &endp);
		return (endp == raw.c_str()) ? fallback : v;
	}

	struct CebxLineAnchorCmp
	{
		bool operator()(const CebxVisualLine& a, const CebxVisualLine& b) const
		{
			return a.anchor_y < b.anchor_y;
		}
	};

	struct CebxFragXCmp
	{
		bool operator()(const CebxGlyphFrag& a, const CebxGlyphFrag& b) const
		{
			if (std::fabs(a.x - b.x) > 0.25)
				return a.x < b.x;
			return a.seq < b.seq;
		}
	};

	void clusterFragsToText(const std::vector<CebxGlyphFrag>& frags, std::string& out)
	{
		if (frags.empty())
			return;
		std::vector<CebxVisualLine> lines;
		for (size_t i = 0; i < frags.size(); ++i)
		{
			const CebxGlyphFrag& f = frags[i];
			size_t match = lines.size();
			for (size_t j = lines.size(); j > 0; --j)
			{
				if (std::fabs(f.y - lines[j - 1u].anchor_y) <= 6.0)
				{
					match = j - 1u;
					break;
				}
			}
			if (match == lines.size())
			{
				CebxVisualLine nl;
				nl.anchor_y = f.y;
				nl.frags.push_back(f);
				lines.push_back(nl);
			}
			else
			{
				lines[match].frags.push_back(f);
			}
		}
		std::stable_sort(lines.begin(), lines.end(), CebxLineAnchorCmp());
		for (size_t i = 0; i < lines.size(); ++i)
		{
			std::stable_sort(lines[i].frags.begin(), lines[i].frags.end(), CebxFragXCmp());
			std::string line;
			for (size_t j = 0; j < lines[i].frags.size(); ++j)
				line += lines[i].frags[j].text;
			line = trimAscii(line);
			if (!line.empty())
				appendParagraphBlock(out, line);
		}
	}

	struct CebxPageData
	{
		std::string page_id;
		std::string base_loc;
		std::string page_dir;
		XmlDocGuard content_doc;
		std::vector<xmlDocPtr> owned_res_docs;
		std::map<std::string, std::string> text_plain_map;
		std::map<std::string, std::vector<CebxGlyphFrag> > text_frags_map;
		std::map<std::string, std::vector<std::string> > cgu_text_refs;
		std::vector<std::string> image_paths;
		std::vector<std::pair<std::string, std::string> > ifc_refs; // (ifc_vfs_path, "all" or idx)

		~CebxPageData()
		{
			for (size_t i = 0; i < owned_res_docs.size(); ++i)
			{
				if (owned_res_docs[i])
					xmlFreeDoc(owned_res_docs[i]);
			}
		}
	};
} // namespace

struct CEBXParser::Implementation
{
	std::string m_file_name;
	const char* m_buffer;
	size_t m_buffer_size;
	bool m_verbose_logging;
	std::ostream* m_log_stream;
	bool m_manage_xml_parser;
	ImageParserCallback m_image_callback;
	void* m_image_user_data;
	std::string m_password;
	bool m_has_password;
	bool m_error;
	bool m_encrypted;
	std::vector<Link> m_links;

	Implementation()
		: m_buffer(NULL),
		  m_buffer_size(0),
		  m_verbose_logging(false),
		  m_log_stream(&std::cerr),
		  m_manage_xml_parser(true),
		  m_image_callback(NULL),
		  m_image_user_data(NULL),
		  m_has_password(false),
		  m_error(false),
		  m_encrypted(false)
	{
	}

	bool loadContainer(std::map<std::string, std::string>& out_vfs, BsgSchema& out_bsg, bool& out_has_bsg)
	{
		out_vfs.clear();
		out_has_bsg = false;
		std::string raw;
		const unsigned char* ptr = NULL;
		size_t sz = 0;

		if (m_buffer != NULL)
		{
			if (m_buffer_size == 0 || m_buffer_size > kMaxCebxFileBytes)
				return false;
			ptr = reinterpret_cast<const unsigned char*>(m_buffer);
			sz = m_buffer_size;
		}
		else
		{
			std::string prefix;
			if (!readFilePrefix(m_file_name, prefix, 64u))
				return false;
			if (!looksLikeXdaHeader(reinterpret_cast<const unsigned char*>(prefix.data()), prefix.size()))
				return false;
			if (!readWholeFile(m_file_name, raw) || raw.empty() || raw.size() > kMaxCebxFileBytes)
				return false;
			ptr = reinterpret_cast<const unsigned char*>(raw.data());
			sz = raw.size();
		}

		bool enc = false;
		if (!loadXdaVfs(ptr, sz, out_vfs, enc))
		{
			if (enc)
				m_encrypted = true;
			return false;
		}
		if (enc)
		{
			m_encrypted = true;
			return true;
		}

		std::map<std::string, std::string>::const_iterator bsg_it = out_vfs.find("__ECSEnv/01/Schema.bsg");
		if (bsg_it == out_vfs.end())
		{
			for (std::map<std::string, std::string>::const_iterator it = out_vfs.begin(); it != out_vfs.end(); ++it)
			{
				if (endsWithIgnoreCase(it->first, ".bsg"))
				{
					bsg_it = it;
					break;
				}
			}
		}
		if (bsg_it != out_vfs.end())
			out_has_bsg = parseBsgSchema(bsg_it->second, out_bsg);
		return true;
	}

	const std::string* findVfsEntry(
		const std::map<std::string, std::string>& vfs,
		const std::string& path,
		std::string* out_norm = NULL) const
	{
		std::string norm = normalizeVfsPath(path);
		if (out_norm)
			*out_norm = norm;
		if (norm.empty())
			return NULL;
		std::map<std::string, std::string>::const_iterator it = vfs.find(norm);
		if (it != vfs.end())
			return &it->second;
		std::string lower_target = toLowerAscii(norm);
		for (std::map<std::string, std::string>::const_iterator sit = vfs.begin(); sit != vfs.end(); ++sit)
		{
			if (toLowerAscii(sit->first) == lower_target)
				return &sit->second;
		}
		return NULL;
	}

	xmlDocPtr parseVfsXml(
		const std::map<std::string, std::string>& vfs,
		const std::string& path,
		const BsgSchema& bsg,
		bool has_bsg,
		XmlParseMode mode)
	{
		const std::string* raw_ptr = findVfsEntry(vfs, path);
		if (!raw_ptr)
			return NULL;
		const std::string& raw = *raw_ptr;
		if (raw.size() >= 5 && std::memcmp(raw.data(), "??SXC", 5) == 0)
		{
			if (!has_bsg)
				return NULL;
			return decodeSxcToXmlDoc(raw, bsg, m_manage_xml_parser);
		}
		std::string utf8 = normalizeTextEncodingToUtf8(raw);
		return parseXmlBuffer(utf8, mode, m_manage_xml_parser);
	}

	std::string resolveRelativePath(const std::string& base_dir, const std::string& rel) const
	{
		if (rel.empty())
			return "";
		if (rel[0] == '/')
			return normalizeVfsPath(rel);
		if (base_dir.empty())
			return normalizeVfsPath(rel);
		return normalizeVfsPath(base_dir + "/" + rel);
	}

	void parseResXml(
		xmlNodePtr res_root,
		const std::string& res_file_dir,
		CebxPageData& target)
	{
		if (!res_root)
			return;
		std::string base_loc = xmlAttrValue(res_root, "BaseLoc");
		std::string media_base = base_loc.empty() ? res_file_dir : resolveRelativePath(res_file_dir, base_loc);

		for (xmlNodePtr cat = res_root->children; cat != NULL; cat = cat->next)
		{
			if (cat->type != XML_ELEMENT_NODE)
				continue;
			std::string cname = xmlLocalName(cat);
			if (cname == "Texts")
			{
				for (xmlNodePtr tn = cat->children; tn != NULL; tn = tn->next)
				{
					if (tn->type != XML_ELEMENT_NODE || xmlLocalName(tn) != "Text")
						continue;
					std::string tid = xmlAttrValue(tn, "ID");
					if (tid.empty())
						continue;
					std::string combined;
					std::vector<CebxGlyphFrag> frags;
					double cur_x = 0.0;
					double cur_y = 0.0;
					for (xmlNodePtr tc = tn->children; tc != NULL; tc = tc->next)
					{
						if (tc->type != XML_ELEMENT_NODE || xmlLocalName(tc) != "TextCode")
							continue;
						std::string xs = xmlAttrValue(tc, "x");
						std::string ys = xmlAttrValue(tc, "y");
						if (!xs.empty())
							cur_x = parseDoubleOr(xs, cur_x);
						else
							cur_x += 1.0;
						if (!ys.empty())
							cur_y = parseDoubleOr(ys, cur_y);
						std::string ch = xmlNodeText(tc);
						if (!ch.empty())
						{
							combined += ch;
							CebxGlyphFrag frag;
							frag.x = cur_x;
							frag.y = cur_y;
							frag.seq = frags.size();
							frag.text = ch;
							frags.push_back(frag);
						}
					}
					if (!combined.empty())
					{
						target.text_plain_map[tid] = combined;
						target.text_frags_map[tid] = frags;
					}
				}
			}
			else if (cname == "Images")
			{
				for (xmlNodePtr in = cat->children; in != NULL; in = in->next)
				{
					if (in->type != XML_ELEMENT_NODE)
						continue;
					std::string iname = xmlLocalName(in);
					if (iname == "ImageFileCluster")
					{
						std::string bloc = xmlAttrValue(in, "BaseLoc");
						if (!bloc.empty())
							target.ifc_refs.push_back(std::make_pair(resolveRelativePath(media_base, bloc), "all"));
					}
					else if (iname == "Image")
					{
						for (xmlNodePtr sub = in->children; sub != NULL; sub = sub->next)
						{
							if (sub->type != XML_ELEMENT_NODE || xmlLocalName(sub) != "Data")
								continue;
							for (xmlNodePtr dch = sub->children; dch != NULL; dch = dch->next)
							{
								if (dch->type != XML_ELEMENT_NODE)
									continue;
								std::string dn = xmlLocalName(dch);
								if (dn == "ImageFile" || dn == "ImageFileEx")
								{
									std::string rel = trimAscii(xmlNodeText(dch));
									if (!rel.empty())
										target.image_paths.push_back(resolveRelativePath(media_base, rel));
								}
							}
						}
					}
				}
			}
			else if (cname == "CompositeGraphicUnits")
			{
				for (xmlNodePtr cgu = cat->children; cgu != NULL; cgu = cgu->next)
				{
					if (cgu->type != XML_ELEMENT_NODE || xmlLocalName(cgu) != "CompositeGraphicUnit")
						continue;
					std::string cid = xmlAttrValue(cgu, "ID");
					if (cid.empty())
						continue;
					std::vector<std::string> refs;
					collectPageObjectRefs(cgu, refs);
					if (!refs.empty())
						target.cgu_text_refs[cid] = refs;
				}
			}
		}
	}

	void collectPageObjectRefs(xmlNodePtr node, std::vector<std::string>& out_refs, int depth = 0)
	{
		if (!node || depth > kMaxXmlDepth)
			return;
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname == "PageObject" || lname == "Text")
			{
				std::string bref = xmlAttrValue(ch, "BaseRef");
				if (!bref.empty())
					out_refs.push_back(bref);
			}
			else if (lname == "URI")
			{
				std::string uri = trimAscii(xmlAttrValue(ch, "URI"));
				if (uri.empty())
					uri = trimAscii(xmlNodeText(ch));
				if (!uri.empty())
					m_links.push_back(Link(uri, uri, 0));
			}
			collectPageObjectRefs(ch, out_refs, depth + 1);
		}
	}

	void collectBlockRefsById(
		xmlNodePtr node,
		std::map<std::string, std::vector<std::string> >& block_refs,
		std::vector<std::string>& block_order,
		int depth = 0)
	{
		if (!node || depth > kMaxXmlDepth)
			return;
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname == "PageBlock")
			{
				std::string bid = xmlAttrValue(ch, "ID");
				if (!bid.empty())
				{
					std::vector<std::string> refs;
					collectPageObjectRefs(ch, refs, depth + 1);
					block_refs[bid] = refs;
					block_order.push_back(bid);
				}
			}
			else if (lname == "URI")
			{
				std::string uri = trimAscii(xmlAttrValue(ch, "URI"));
				if (uri.empty())
					uri = trimAscii(xmlNodeText(ch));
				if (!uri.empty())
					m_links.push_back(Link(uri, uri, 0));
			}
			collectBlockRefsById(ch, block_refs, block_order, depth + 1);
		}
	}

	void collectAttachmentsFromNode(
		xmlNodePtr node,
		const std::string& base_dir,
		std::vector<std::string>& out_paths,
		int depth = 0) const
	{
		if (!node || depth > kMaxXmlDepth)
			return;
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname == "Attachment")
			{
				std::string loc = trimAscii(xmlNodeText(ch));
				if (loc.empty())
					loc = trimAscii(xmlAttrValue(ch, "BaseLoc"));
				if (!loc.empty())
					out_paths.push_back(resolveRelativePath(base_dir, loc));
			}
			collectAttachmentsFromNode(ch, base_dir, out_paths, depth + 1);
		}
	}

	bool hasSecurityProtection(
		xmlNodePtr doc_root,
		const std::string& doc_dir,
		const std::map<std::string, std::string>& vfs,
		const BsgSchema& bsg,
		bool has_bsg,
		XmlParseMode mode)
	{
		std::vector<std::string> sec_files;
		bool direct_sec = false;
		auto scan = [&](xmlNodePtr node, auto& self, int depth) -> void {
			if (!node || depth > kMaxXmlDepth || direct_sec)
				return;
			for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string lname = xmlLocalName(ch);
				if (lname == "LocalSecurity" || lname == "DRMSecurity")
				{
					direct_sec = true;
					return;
				}
				if (lname == "Security" || lname == "SecurityFile")
				{
					std::string ref = trimAscii(xmlAttrValue(ch, "BaseLoc"));
					if (ref.empty())
						ref = trimAscii(xmlNodeText(ch));
					if (!ref.empty())
						sec_files.push_back(resolveRelativePath(doc_dir, ref));
				}
				self(ch, self, depth + 1);
			}
		};
		scan(doc_root, scan, 0);
		if (direct_sec)
			return true;

		for (size_t i = 0; i < sec_files.size(); ++i)
		{
			XmlDocGuard sdoc(parseVfsXml(vfs, sec_files[i], bsg, has_bsg, mode));
			xmlNodePtr sroot = sdoc.doc ? xmlDocGetRootElement(sdoc.doc) : NULL;
			if (sroot)
			{
				scan(sroot, scan, 0);
				if (direct_sec)
					return true;
			}
		}
		return false;
	}

	void collectPagesRecursive(xmlNodePtr node, std::vector<std::pair<std::string, std::string> >& pages, int depth = 0) const
	{
		if (!node || depth > kMaxXmlDepth)
			return;
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname == "Page")
			{
				std::string pid = xmlAttrValue(ch, "ID");
				std::string bloc = xmlAttrValue(ch, "BaseLoc");
				if (!bloc.empty())
					pages.push_back(std::make_pair(pid, bloc));
			}
			else if (lname == "Pages" || lname == "PageSet")
			{
				collectPagesRecursive(ch, pages, depth + 1);
			}
		}
	}

	void resolveBlockText(
		const CebxPageData& page,
		const std::string& block_id,
		const std::map<std::string, std::vector<std::string> >& block_refs,
		const CebxPageData* public_res,
		std::string& out_plain,
		std::vector<CebxGlyphFrag>& out_frags) const
	{
		std::map<std::string, std::vector<std::string> >::const_iterator bit = block_refs.find(block_id);
		if (bit == block_refs.end())
			return;

		auto appendRef = [&](const std::string& ref_id) {
			std::map<std::string, std::string>::const_iterator tit = page.text_plain_map.find(ref_id);
			if (tit != page.text_plain_map.end())
			{
				out_plain += tit->second;
				std::map<std::string, std::vector<CebxGlyphFrag> >::const_iterator fit = page.text_frags_map.find(ref_id);
				if (fit != page.text_frags_map.end())
					out_frags.insert(out_frags.end(), fit->second.begin(), fit->second.end());
				return;
			}
			if (public_res)
			{
				tit = public_res->text_plain_map.find(ref_id);
				if (tit != public_res->text_plain_map.end())
				{
					out_plain += tit->second;
					std::map<std::string, std::vector<CebxGlyphFrag> >::const_iterator fit = public_res->text_frags_map.find(ref_id);
					if (fit != public_res->text_frags_map.end())
						out_frags.insert(out_frags.end(), fit->second.begin(), fit->second.end());
					return;
				}
			}
			std::map<std::string, std::vector<std::string> >::const_iterator cit = page.cgu_text_refs.find(ref_id);
			if (cit != page.cgu_text_refs.end())
			{
				for (size_t k = 0; k < cit->second.size(); ++k)
				{
					std::map<std::string, std::string>::const_iterator sub = page.text_plain_map.find(cit->second[k]);
					if (sub != page.text_plain_map.end())
						out_plain += sub->second;
					std::map<std::string, std::vector<CebxGlyphFrag> >::const_iterator sfit = page.text_frags_map.find(cit->second[k]);
					if (sfit != page.text_frags_map.end())
						out_frags.insert(out_frags.end(), sfit->second.begin(), sfit->second.end());
				}
			}
		};

		for (size_t i = 0; i < bit->second.size(); ++i)
			appendRef(bit->second[i]);
	}

	void extractIfcImages(
		const std::string& ifc_path,
		const std::string& ifc_bytes,
		std::string& out_ocr) const
	{
		if (!m_image_callback || ifc_bytes.size() < 14 || std::memcmp(ifc_bytes.data(), "!IFC", 4) != 0)
			return;
		const unsigned char* d = reinterpret_cast<const unsigned char*>(ifc_bytes.data());
		uint8_t comp_unit = d[8];
		uint8_t comp_method = d[9];
		uint32_t main_idx_off = readU32LE(d + ifc_bytes.size() - 4u);
		if (main_idx_off > ifc_bytes.size() - 8u)
			return;
		uint32_t idx_count = readU32LE(d + main_idx_off);
		size_t mp = main_idx_off + 4u;
		const size_t desc_len = 17u;
		if (idx_count > 1024u || static_cast<size_t>(idx_count) * desc_len > ifc_bytes.size() - 4u - mp)
			return;

		for (uint32_t idx = 0; idx < idx_count; ++idx)
		{
			const unsigned char* md = d + mp + static_cast<size_t>(idx) * desc_len;
			uint32_t sec_idx_pos = readU32LE(md + 3);
			uint32_t sec_len = readU32LE(md + 7);
			uint8_t color_space = md[11];
			uint8_t bit_mode = md[12];
			uint16_t img_count = readU16LE(md + 13);
			if (color_space != 0)
				continue;
			if (sec_idx_pos > ifc_bytes.size() - 4u ||
			    static_cast<size_t>(img_count) * 14u > ifc_bytes.size() - 4u - sec_idx_pos)
				continue;

			for (uint16_t k = 0; k < img_count; ++k)
			{
				const unsigned char* im = d + sec_idx_pos + static_cast<size_t>(k) * 14u;
				uint32_t ds_pos = readU32LE(im + 0);
				uint32_t d_off = readU32LE(im + 4);
				uint16_t d_len = readU16LE(im + 8);
				uint16_t w = readU16LE(im + 10);
				uint16_t h = readU16LE(im + 12);
				if (w < 16 || h < 16 || ds_pos >= ifc_bytes.size() - 4u)
					continue;

				std::string raw_px;
				if (comp_unit == 1 && comp_method == 1)
				{
					if (sec_len == 0 || ds_pos > ifc_bytes.size() || sec_len > ifc_bytes.size() - ds_pos)
						continue;
					std::string sec_raw;
					if (!zlibInflateBounded(d + ds_pos, sec_len, kMaxStreamBytes, sec_raw))
						continue;
					if (d_off > sec_raw.size() || d_len > sec_raw.size() - d_off)
						continue;
					raw_px.assign(sec_raw, d_off, d_len);
				}
				else if (comp_unit == 2 && comp_method == 1)
				{
					if (ds_pos > ifc_bytes.size() || d_off > ifc_bytes.size() - ds_pos ||
					    d_len > ifc_bytes.size() - ds_pos - d_off)
						continue;
					if (!zlibInflateBounded(d + ds_pos + d_off, d_len, kMaxDocumentImageBytes, raw_px))
						continue;
				}
				else if (comp_unit == 0)
				{
					if (ds_pos > ifc_bytes.size() || d_off > ifc_bytes.size() - ds_pos ||
					    d_len > ifc_bytes.size() - ds_pos - d_off)
						continue;
					raw_px.assign(ifc_bytes, ds_pos + d_off, d_len);
				}

				std::string bmp;
				if (wrapPixelsAsBmp(
					    w,
					    h,
					    bit_mode,
					    reinterpret_cast<const unsigned char*>(raw_px.data()),
					    raw_px.size(),
					    bmp))
				{
					std::string tag = "#" + std::to_string(idx) + "_" + std::to_string(k) + ".bmp";
					std::string ocr = trimAscii(m_image_callback(
						ifc_path + tag, bmp.data(), bmp.size(), m_image_user_data));
					if (!ocr.empty())
						appendParagraphBlock(out_ocr, ocr);
				}
			}
		}
	}

	void extractMainDocHints(xmlNodePtr main_root, std::string& out_doc_root, std::string* out_cover) const
	{
		if (!main_root)
			return;
		for (xmlNodePtr ch = main_root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "DocBody")
				continue;
			for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
			{
				if (sub->type != XML_ELEMENT_NODE)
					continue;
				std::string sl = xmlLocalName(sub);
				if (sl == "DocRoot")
				{
					std::string p = trimAscii(xmlNodeText(sub));
					if (!p.empty())
						out_doc_root = p;
				}
				else if (out_cover && sl == "DocInfo")
				{
					for (xmlNodePtr di = sub->children; di != NULL; di = di->next)
					{
						if (di->type == XML_ELEMENT_NODE && xmlLocalName(di) == "Cover")
							*out_cover = normalizeVfsPath(trimAscii(xmlNodeText(di)));
					}
				}
			}
		}
	}

	std::string extractAllText(XmlParseMode mode, FormattingStyle& formatting)
	{
		m_error = false;
		m_encrypted = false;
		m_links.clear();

		std::map<std::string, std::string> vfs;
		BsgSchema bsg;
		bool has_bsg = false;
		if (!loadContainer(vfs, bsg, has_bsg))
		{
			m_error = true;
			return "";
		}
		if (m_encrypted)
		{
			m_error = true;
			return "";
		}

		XmlDocGuard main_doc(parseVfsXml(vfs, "__main.xml", bsg, has_bsg, mode));
		xmlNodePtr main_root = main_doc.doc ? xmlDocGetRootElement(main_doc.doc) : NULL;
		if (!main_root)
		{
			m_error = true;
			return "";
		}
		if (hasSecurityProtection(main_root, "", vfs, bsg, has_bsg, mode))
		{
			m_encrypted = true;
			m_error = true;
			return "";
		}

		std::string doc_root_path = "/Doc_1/Document.xml";
		std::string cover_path;
		extractMainDocHints(main_root, doc_root_path, &cover_path);

		std::string norm_doc_root = normalizeVfsPath(doc_root_path);
		std::string doc_dir = dirOfZipPath(norm_doc_root);
		XmlDocGuard doc_doc(parseVfsXml(vfs, norm_doc_root, bsg, has_bsg, mode));
		xmlNodePtr doc_root = doc_doc.doc ? xmlDocGetRootElement(doc_doc.doc) : NULL;
		if (!doc_root)
		{
			m_error = true;
			return "";
		}

		if (hasSecurityProtection(doc_root, doc_dir, vfs, bsg, has_bsg, mode))
		{
			m_encrypted = true;
			m_error = true;
			return "";
		}

		std::vector<std::string> public_res_paths;
		std::string struct_root_path;
		for (xmlNodePtr ch = doc_root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname == "CommonData")
			{
				for (xmlNodePtr cd = ch->children; cd != NULL; cd = cd->next)
				{
					if (cd->type == XML_ELEMENT_NODE && xmlLocalName(cd) == "PublicRes")
					{
						std::string p = trimAscii(xmlNodeText(cd));
						if (!p.empty())
							public_res_paths.push_back(resolveRelativePath(doc_dir, p));
					}
				}
			}
			else if (lname == "StructureRoot")
			{
				std::string p = trimAscii(xmlNodeText(ch));
				if (!p.empty())
					struct_root_path = resolveRelativePath(doc_dir, p);
			}
		}

		CebxPageData public_res;
		for (size_t i = 0; i < public_res_paths.size(); ++i)
		{
			xmlDocPtr rdoc = parseVfsXml(vfs, public_res_paths[i], bsg, has_bsg, mode);
			if (rdoc)
			{
				public_res.owned_res_docs.push_back(rdoc);
				parseResXml(xmlDocGetRootElement(rdoc), dirOfZipPath(public_res_paths[i]), public_res);
			}
		}

		std::vector<std::pair<std::string, std::string> > page_entries;
		collectPagesRecursive(doc_root, page_entries);

		std::vector<CebxPageData*> pages;
		std::map<std::string, size_t> page_id_to_idx;
		std::vector<std::map<std::string, std::vector<std::string> > > page_block_refs;
		std::vector<std::vector<std::string> > page_block_orders;
		std::vector<std::string> attachment_paths;

		for (size_t i = 0; i < page_entries.size(); ++i)
		{
			CebxPageData* pd = new CebxPageData();
			pd->page_id = page_entries[i].first;
			pd->base_loc = resolveRelativePath(doc_dir, page_entries[i].second);
			pd->page_dir = dirOfZipPath(pd->base_loc);
			pd->content_doc.reset(parseVfsXml(vfs, pd->base_loc, bsg, has_bsg, mode));
			xmlNodePtr proot = pd->content_doc.doc ? xmlDocGetRootElement(pd->content_doc.doc) : NULL;
			std::map<std::string, std::vector<std::string> > brefs;
			std::vector<std::string> borders;

			if (proot)
			{
				for (xmlNodePtr ch = proot->children; ch != NULL; ch = ch->next)
				{
					if (ch->type != XML_ELEMENT_NODE)
						continue;
					std::string lname = xmlLocalName(ch);
					if (lname == "PageRes")
					{
						std::string rp = trimAscii(xmlNodeText(ch));
						if (!rp.empty())
						{
							std::string full_rp = resolveRelativePath(pd->page_dir, rp);
							xmlDocPtr rdoc = parseVfsXml(vfs, full_rp, bsg, has_bsg, mode);
							if (rdoc)
							{
								pd->owned_res_docs.push_back(rdoc);
								parseResXml(xmlDocGetRootElement(rdoc), dirOfZipPath(full_rp), *pd);
							}
						}
					}
					else if (lname == "Annot")
					{
						collectAttachmentsFromNode(ch, pd->page_dir, attachment_paths);
					}
				}
				collectBlockRefsById(proot, brefs, borders);
				collectAttachmentsFromNode(proot, pd->page_dir, attachment_paths);
			}

			if (!pd->page_id.empty())
				page_id_to_idx[pd->page_id] = pages.size();
			pages.push_back(pd);
			page_block_refs.push_back(brefs);
			page_block_orders.push_back(borders);
		}

		// Clean helper RAII for pages
		struct PagesCleanup
		{
			std::vector<CebxPageData*>& vec;
			explicit PagesCleanup(std::vector<CebxPageData*>& v) : vec(v) {}
			~PagesCleanup()
			{
				for (size_t i = 0; i < vec.size(); ++i)
					delete vec[i];
			}
		} pages_guard(pages);

		std::string result;
		std::set<std::pair<size_t, std::string> > visited_blocks;

		// 1. Primary path: StructureRoot logical reading order
		if (!struct_root_path.empty())
		{
			XmlDocGuard sr_doc(parseVfsXml(vfs, struct_root_path, bsg, has_bsg, mode));
			xmlNodePtr sr_root = sr_doc.doc ? xmlDocGetRootElement(sr_doc.doc) : NULL;
			if (sr_root)
			{
				auto collectParaText = [&](xmlNodePtr para_node) -> std::string {
					std::string buf;
					auto walkFrag = [&](xmlNodePtr frag, auto& self, int d) -> void {
						if (!frag || d > kMaxXmlDepth)
							return;
						for (xmlNodePtr ch = frag->children; ch != NULL; ch = ch->next)
						{
							if (ch->type != XML_ELEMENT_NODE)
								continue;
							std::string lname = xmlLocalName(ch);
							if (lname == "Fragment")
							{
								std::string pid = xmlAttrValue(ch, "PageID");
								std::map<std::string, size_t>::const_iterator pit = page_id_to_idx.find(pid);
								for (xmlNodePtr fc = ch->children; fc != NULL; fc = fc->next)
								{
									if (fc->type != XML_ELEMENT_NODE)
										continue;
									std::string fn = xmlLocalName(fc);
									if (fn == "Marker")
									{
										if (xmlAttrValue(fc, "Type") == "Tab")
											buf += '\t';
									}
									else if (fn == "Piece" && pit != page_id_to_idx.end())
									{
										for (xmlNodePtr pc = fc->children; pc != NULL; pc = pc->next)
										{
											if (pc->type == XML_ELEMENT_NODE && xmlLocalName(pc) == "ReferenceBlockList")
											{
												std::string rbl = xmlNodeText(pc);
												for (size_t k = 0; k < rbl.size(); ++k)
												{
													if (rbl[k] == '[' || rbl[k] == ']')
														rbl[k] = ' ';
												}
												std::istringstream iss(rbl);
												std::string bid;
												while (iss >> bid)
												{
													size_t pidx = pit->second;
													visited_blocks.insert(std::make_pair(pidx, bid));
													std::vector<CebxGlyphFrag> unused;
													resolveBlockText(*pages[pidx], bid, page_block_refs[pidx], &public_res, buf, unused);
												}
											}
										}
									}
								}
							}
							else
							{
								self(ch, self, d + 1);
							}
						}
					};
					walkFrag(para_node, walkFrag, 0);
					return trimAscii(buf);
				};

				auto walkStruct = [&](xmlNodePtr node, auto& self, int d) -> void {
					if (!node || d > kMaxXmlDepth)
						return;
					for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
					{
						if (ch->type != XML_ELEMENT_NODE)
							continue;
						std::string lname = xmlLocalName(ch);
						if (lname == "Paragraph")
						{
							std::string ptxt = collectParaText(ch);
							if (!ptxt.empty())
								appendParagraphBlock(result, ptxt);
						}
						else
						{
							self(ch, self, d + 1);
						}
					}
				};
				walkStruct(sr_root, walkStruct, 0);
			}
		}

		// 2. Fallback / unreferenced PageBlocks across physical pages (headers, footers, CGU labels, CEBX/A)
		for (size_t pidx = 0; pidx < pages.size(); ++pidx)
		{
			std::vector<CebxGlyphFrag> unvisited_frags;
			std::string unvisited_plain;
			for (size_t b = 0; b < page_block_orders[pidx].size(); ++b)
			{
				const std::string& bid = page_block_orders[pidx][b];
				if (visited_blocks.find(std::make_pair(pidx, bid)) != visited_blocks.end())
					continue;
				visited_blocks.insert(std::make_pair(pidx, bid));
				resolveBlockText(*pages[pidx], bid, page_block_refs[pidx], &public_res, unvisited_plain, unvisited_frags);
			}
			if (!unvisited_frags.empty())
			{
				clusterFragsToText(unvisited_frags, result);
			}
			else if (!trimAscii(unvisited_plain).empty())
			{
				appendParagraphBlock(result, trimAscii(unvisited_plain));
			}
		}

		// 3. Embedded page/public images -> OCR callback (excluding <Cover> thumbnail)
		if (formatting.parse_document_images && m_image_callback)
		{
			std::set<std::string> seen_images;
			const std::string lower_cover = toLowerAscii(cover_path);
			auto emitImage = [&](const std::string& img_path) {
				std::string norm_img;
				const std::string* raw_img = findVfsEntry(vfs, img_path, &norm_img);
				const std::string lower_img = toLowerAscii(norm_img);
				if (lower_img.empty() || (!lower_cover.empty() && lower_img == lower_cover))
					return;
				if (!seen_images.insert(lower_img).second)
					return;
				if (!raw_img || raw_img->empty())
					return;
				std::string ocr = trimAscii(m_image_callback(
					norm_img, raw_img->data(), raw_img->size(), m_image_user_data));
				if (!ocr.empty())
					appendParagraphBlock(result, ocr);
			};
			auto emitIfc = [&](const std::string& ifc_path) {
				std::string norm_ifc;
				const std::string* raw_ifc = findVfsEntry(vfs, ifc_path, &norm_ifc);
				const std::string lower_ifc = toLowerAscii(norm_ifc);
				if (lower_ifc.empty() || !seen_images.insert(lower_ifc).second)
					return;
				if (raw_ifc && !raw_ifc->empty())
					extractIfcImages(norm_ifc, *raw_ifc, result);
			};

			for (size_t i = 0; i < pages.size(); ++i)
			{
				for (size_t j = 0; j < pages[i]->image_paths.size(); ++j)
					emitImage(pages[i]->image_paths[j]);
				for (size_t j = 0; j < pages[i]->ifc_refs.size(); ++j)
					emitIfc(pages[i]->ifc_refs[j].first);
			}
			for (size_t j = 0; j < public_res.image_paths.size(); ++j)
				emitImage(public_res.image_paths[j]);
			for (size_t j = 0; j < public_res.ifc_refs.size(); ++j)
				emitIfc(public_res.ifc_refs[j].first);
		}

		// 4. Embedded annotations / attachments (if any)
		if (formatting.parse_embedded_files && !attachment_paths.empty())
		{
			EmbeddedExtractionContext local_ctx;
			EmbeddedExtractionContext* ctx = EmbeddedExtractionContext::current();
			if (!ctx)
			{
				local_ctx.formatting = formatting;
				local_ctx.xml_parse_mode = mode;
				local_ctx.manage_xml_parser = m_manage_xml_parser;
				local_ctx.verbose_logging = m_verbose_logging;
				local_ctx.log_stream = m_log_stream;
				local_ctx.image_callback = m_image_callback;
				local_ctx.image_user_data = m_image_user_data;
				ctx = &local_ctx;
			}
			std::set<std::string> seen_att;
			for (size_t i = 0; i < attachment_paths.size(); ++i)
			{
				const std::string& ap = attachment_paths[i];
				std::string norm_ap;
				const std::string* raw_att = findVfsEntry(vfs, ap, &norm_ap);
				const std::string lower_ap = toLowerAscii(norm_ap);
				if (lower_ap.empty() || !seen_att.insert(lower_ap).second || endsWithIgnoreCase(lower_ap, ".efc"))
					continue;
				if (!raw_att || raw_att->empty())
					continue;
				std::string sub_text;
				if (extractFromEmbeddedBuffer(
					    reinterpret_cast<const unsigned char*>(raw_att->data()),
					    raw_att->size(),
					    norm_ap,
					    *ctx,
					    sub_text) &&
				    !sub_text.empty())
				{
					appendParagraphBlock(result, sub_text);
				}
			}
		}

		return result;
	}
};

CEBXParser::CEBXParser(const std::string& file_name)
	: impl(new Implementation())
{
	impl->m_file_name = file_name;
}

CEBXParser::CEBXParser(const char* buffer, size_t size)
	: impl(new Implementation())
{
	impl->m_file_name = "Memory buffer";
	impl->m_buffer = buffer;
	impl->m_buffer_size = size;
}

CEBXParser::~CEBXParser()
{
	delete impl;
}

void CEBXParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void CEBXParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void CEBXParser::setManageXmlParser(bool manage)
{
	impl->m_manage_xml_parser = manage;
}

void CEBXParser::setImageParserCallback(ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void CEBXParser::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

bool CEBXParser::isCEBX()
{
	impl->m_error = false;
	impl->m_encrypted = false;
	std::string prefix;
	if (impl->m_buffer != NULL)
	{
		return looksLikeXdaHeader(reinterpret_cast<const unsigned char*>(impl->m_buffer), impl->m_buffer_size);
	}
	if (!readFilePrefix(impl->m_file_name, prefix, 64u))
	{
		impl->m_error = true;
		return false;
	}
	return looksLikeXdaHeader(reinterpret_cast<const unsigned char*>(prefix.data()), prefix.size());
}

bool CEBXParser::isEncryptedFile()
{
	if (!isCEBX())
		return false;
	std::map<std::string, std::string> vfs;
	BsgSchema bsg;
	bool has_bsg = false;
	if (!impl->loadContainer(vfs, bsg, has_bsg))
		return impl->m_encrypted;
	if (impl->m_encrypted)
		return true;

	XmlDocGuard main_doc(impl->parseVfsXml(vfs, "__main.xml", bsg, has_bsg, PARSE_XML));
	xmlNodePtr main_root = main_doc.doc ? xmlDocGetRootElement(main_doc.doc) : NULL;
	if (main_root && impl->hasSecurityProtection(main_root, "", vfs, bsg, has_bsg, PARSE_XML))
	{
		impl->m_encrypted = true;
		return true;
	}
	std::string doc_root_path = "/Doc_1/Document.xml";
	impl->extractMainDocHints(main_root, doc_root_path, NULL);
	std::string norm_doc = normalizeVfsPath(doc_root_path);
	XmlDocGuard ddoc(impl->parseVfsXml(vfs, norm_doc, bsg, has_bsg, PARSE_XML));
	xmlNodePtr droot = ddoc.doc ? xmlDocGetRootElement(ddoc.doc) : NULL;
	if (droot && impl->hasSecurityProtection(droot, dirOfZipPath(norm_doc), vfs, bsg, has_bsg, PARSE_XML))
		impl->m_encrypted = true;
	return impl->m_encrypted;
}

void CEBXParser::getLinks(std::vector<Link>& links)
{
	links = impl->m_links;
}

std::string CEBXParser::plainText(XmlParseMode mode, FormattingStyle& formatting)
{
	return impl->extractAllText(mode, formatting);
}

Metadata CEBXParser::metaData()
{
	Metadata meta;
	impl->m_error = false;
	impl->m_encrypted = false;

	std::map<std::string, std::string> vfs;
	BsgSchema bsg;
	bool has_bsg = false;
	if (!impl->loadContainer(vfs, bsg, has_bsg))
	{
		impl->m_error = true;
		return meta;
	}
	if (impl->m_encrypted)
	{
		impl->m_error = true;
		return meta;
	}

	XmlDocGuard main_doc(impl->parseVfsXml(vfs, "__main.xml", bsg, has_bsg, PARSE_XML));
	xmlNodePtr root = main_doc.doc ? xmlDocGetRootElement(main_doc.doc) : NULL;
	if (!root)
	{
		impl->m_error = true;
		return meta;
	}
	if (impl->hasSecurityProtection(root, "", vfs, bsg, has_bsg, PARSE_XML))
	{
		impl->m_encrypted = true;
		impl->m_error = true;
		return meta;
	}

	std::string doc_root_path = "/Doc_1/Document.xml";
	impl->extractMainDocHints(root, doc_root_path, NULL);
	for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
	{
		if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "DocBody")
			continue;
		for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
		{
			if (sub->type != XML_ELEMENT_NODE)
				continue;
			if (xmlLocalName(sub) != "DocInfo")
				continue;
			for (xmlNodePtr di = sub->children; di != NULL; di = di->next)
			{
				if (di->type != XML_ELEMENT_NODE)
					continue;
				std::string dn = xmlLocalName(di);
				if (dn == "Author")
				{
					std::string val = trimAscii(xmlNodeText(di));
					if (!val.empty())
					{
						meta.setAuthorType(Metadata::EXTRACTED);
						meta.setAuthor(val);
					}
				}
				else if (dn == "Title" || dn == "Subject" || dn == "Keywords" || dn == "DocID")
				{
					std::string val = trimAscii(xmlNodeText(di));
					if (!val.empty())
						meta.addField(toLowerAscii(dn), Variant(val));
				}
				else if (dn == "CreatorInfo")
				{
					for (xmlNodePtr ci = di->children; ci != NULL; ci = ci->next)
					{
						if (ci->type != XML_ELEMENT_NODE)
							continue;
						std::string cn = xmlLocalName(ci);
						std::string cv = trimAscii(xmlNodeText(ci));
						if (cv.empty())
							continue;
						if (cn == "CreationDate")
						{
							tm d;
							if (parseFlexibleIsoDate(cv, d))
							{
								meta.setCreationDateType(Metadata::EXTRACTED);
								meta.setCreationDate(d);
							}
						}
						else if (cn == "Creator")
						{
							meta.addField("creator", Variant(cv));
						}
					}
				}
			}
		}
	}

	// Count physical pages if Document.xml is readable
	std::string norm_doc = normalizeVfsPath(doc_root_path);
	XmlDocGuard ddoc(impl->parseVfsXml(vfs, norm_doc, bsg, has_bsg, PARSE_XML));
	xmlNodePtr droot = ddoc.doc ? xmlDocGetRootElement(ddoc.doc) : NULL;
	if (droot)
	{
		if (impl->hasSecurityProtection(droot, dirOfZipPath(norm_doc), vfs, bsg, has_bsg, PARSE_XML))
		{
			impl->m_encrypted = true;
			impl->m_error = true;
			return meta;
		}
		std::vector<std::pair<std::string, std::string> > pages;
		impl->collectPagesRecursive(droot, pages);
		if (!pages.empty())
		{
			meta.setPageCountType(Metadata::EXTRACTED);
			meta.setPageCount(static_cast<int>(pages.size()));
		}
	}

	return meta;
}

bool CEBXParser::error()
{
	return impl->m_error;
}

bool CEBXParser::encrypted()
{
	return impl->m_encrypted;
}
