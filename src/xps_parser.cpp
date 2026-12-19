#include "xps_parser.h"

#include "xml_dom_utils.h"
#include "metadata.h"
#include "misc.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdint.h>
#include <map>
#include <set>
#include <sstream>

using namespace doctotext;
using namespace doctotext::xml_dom_utils;

namespace
{
	static const size_t kMaxXpsXmlBytes = static_cast<size_t>(32) * 1024u * 1024u;
	static const size_t kMaxXpsImageBytes = static_cast<size_t>(16) * 1024u * 1024u;
	static const size_t kMaxXpsDocuments = 256u;
	static const size_t kMaxXpsPages = 5000u;

	struct Matrix2D
	{
		double a, b, c, d, e, f;
		Matrix2D() : a(1.0), b(0.0), c(0.0), d(1.0), e(0.0), f(0.0) {}
		Matrix2D(double a_, double b_, double c_, double d_, double e_, double f_)
			: a(a_), b(b_), c(c_), d(d_), e(e_), f(f_) {}

		Matrix2D multiply(const Matrix2D& rhs) const
		{
			return Matrix2D(
				a * rhs.a + c * rhs.b,
				b * rhs.a + d * rhs.b,
				a * rhs.c + c * rhs.d,
				b * rhs.c + d * rhs.d,
				a * rhs.e + c * rhs.f + e,
				b * rhs.e + d * rhs.f + f
			);
		}

		void transform(double x, double y, double& out_x, double& out_y) const
		{
			out_x = a * x + c * y + e;
			out_y = b * x + d * y + f;
		}
	};

	struct XpsGlyphSpec
	{
		std::string gid;
		double adv;
		bool has_adv;
		bool has_numeric_gid;
		int cp_cnt;
		int gl_cnt;
		XpsGlyphSpec() : adv(0.0), has_adv(false), has_numeric_gid(false), cp_cnt(1), gl_cnt(1) {}
	};

	struct XpsTextFragment
	{
		double px;
		double py;
		double end_px;
		double font_size;
		size_t seq;
		bool is_rtl;
		std::string font_uri;
		std::vector<XpsGlyphSpec> glyph_specs;
		std::string text;
	};

	struct XpsVisualLine
	{
		double anchor_y;
		double anchor_sz;
		bool has_rtl;
		std::vector<XpsTextFragment> frags;
	};

	void appendUtf8Codepoint(uint32_t cp, std::string& out)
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

	// Converts UTF-16 LE/BE XML (common in Microsoft XPS producers) or BOM-prefixed UTF-8 into clean UTF-8
	// so both libxml2 and DocToTextXmlFixer (FIX_XML) can process it uniformly.
	std::string normalizeXpsXmlEncoding(const std::string& raw)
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
			const unsigned char b0 = static_cast<unsigned char>(raw[0]);
			const unsigned char b1 = static_cast<unsigned char>(raw[1]);
			const bool is_le = (b0 == 0xFFu && b1 == 0xFEu);
			const bool is_be = (b0 == 0xFEu && b1 == 0xFFu);
			if (is_le || is_be)
			{
				std::string utf8;
				utf8.reserve(raw.size());
				size_t i = 2;
				while (i + 1 < raw.size())
				{
					const unsigned char c0 = static_cast<unsigned char>(raw[i]);
					const unsigned char c1 = static_cast<unsigned char>(raw[i + 1]);
					const uint16_t u1 = is_le
						? static_cast<uint16_t>(c0 | (static_cast<uint16_t>(c1) << 8u))
						: static_cast<uint16_t>((static_cast<uint16_t>(c0) << 8u) | c1);
					i += 2;

					uint32_t cp = u1;
					if (u1 >= 0xD800u && u1 <= 0xDBFFu && i + 1 < raw.size())
					{
						const unsigned char n0 = static_cast<unsigned char>(raw[i]);
						const unsigned char n1 = static_cast<unsigned char>(raw[i + 1]);
						const uint16_t u2 = is_le
							? static_cast<uint16_t>(n0 | (static_cast<uint16_t>(n1) << 8u))
							: static_cast<uint16_t>((static_cast<uint16_t>(n0) << 8u) | n1);
						if (u2 >= 0xDC00u && u2 <= 0xDFFFu)
						{
							cp = 0x10000u + (((static_cast<uint32_t>(u1) - 0xD800u) << 10u) |
							                 (static_cast<uint32_t>(u2) - 0xDC00u));
							i += 2;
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
					appendUtf8Codepoint(cp, utf8);
				}
				return utf8;
			}
		}
		return raw;
	}

	bool openZip(const std::string* file_name,
	             const char* buffer,
	             size_t buffer_size,
	             DocToTextUnzip& zipfile,
	             std::ostream& log_stream)
	{
		zipfile.setLogStream(log_stream);
		if (buffer != NULL && buffer_size > 0)
			zipfile.setBuffer(buffer, buffer_size);
		else if (file_name != NULL && !file_name->empty())
			zipfile.setArchiveFile(*file_name);
		else
			return false;
		if (!zipfile.open())
			return false;
		zipfile.loadDirectory();
		return true;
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

	std::string toLowerAscii(const std::string& s)
	{
		std::string out = s;
		for (size_t i = 0; i < out.size(); ++i)
		{
			out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
		}
		return out;
	}

	bool isRasterImageExt(const std::string& path)
	{
		return endsWithIgnoreCase(path, ".png") ||
		       endsWithIgnoreCase(path, ".jpg") ||
		       endsWithIgnoreCase(path, ".jpeg") ||
		       endsWithIgnoreCase(path, ".tif") ||
		       endsWithIgnoreCase(path, ".tiff") ||
		       endsWithIgnoreCase(path, ".bmp") ||
		       endsWithIgnoreCase(path, ".dib") ||
		       endsWithIgnoreCase(path, ".webp") ||
		       endsWithIgnoreCase(path, ".gif") ||
		       endsWithIgnoreCase(path, ".jfif") ||
		       endsWithIgnoreCase(path, ".jp2") ||
		       endsWithIgnoreCase(path, ".j2k") ||
		       endsWithIgnoreCase(path, ".jpx") ||
		       endsWithIgnoreCase(path, ".fit") ||
		       endsWithIgnoreCase(path, ".fits") ||
		       endsWithIgnoreCase(path, ".pix");
	}

	int parsePositiveIntOr(const std::string& raw, int fallback)
	{
		if (raw.empty())
			return fallback;
		char* endp = NULL;
		long v = std::strtol(raw.c_str(), &endp, 10);
		if (endp == raw.c_str() || v <= 0 || v > 1000000L)
			return fallback;
		return static_cast<int>(v);
	}

	double parseDoubleOr(const std::string& raw, double fallback)
	{
		if (raw.empty())
			return fallback;
		char* endp = NULL;
		double v = std::strtod(raw.c_str(), &endp);
		return (endp != raw.c_str() && std::isfinite(v)) ? v : fallback;
	}

	Matrix2D parseXpsMatrix(const std::string& raw)
	{
		if (raw.empty())
			return Matrix2D();
		double v[6] = {1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
		const char* p = raw.c_str();
		int parsed = 0;
		while (parsed < 6 && *p != '\0')
		{
			while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',')
				++p;
			if (*p == '\0')
				break;
			char* endp = NULL;
			double val = std::strtod(p, &endp);
			if (endp == p || !std::isfinite(val))
				return Matrix2D();
			v[parsed++] = val;
			p = endp;
		}
		if (parsed == 6)
			return Matrix2D(v[0], v[1], v[2], v[3], v[4], v[5]);
		return Matrix2D();
	}

	size_t decodeUtf8Next(const std::string& s, size_t& pos, uint32_t& cp)
	{
		if (pos >= s.size())
		{
			cp = 0;
			return 0;
		}
		unsigned char c0 = static_cast<unsigned char>(s[pos]);
		if ((c0 & 0x80u) == 0)
		{
			cp = c0;
			pos += 1;
			return 1;
		}
		size_t len = 1;
		uint32_t val = 0xFFFDu;
		if ((c0 & 0xE0u) == 0xC0u)
		{
			len = 2;
			val = c0 & 0x1Fu;
		}
		else if ((c0 & 0xF0u) == 0xE0u)
		{
			len = 3;
			val = c0 & 0x0Fu;
		}
		else if ((c0 & 0xF8u) == 0xF0u)
		{
			len = 4;
			val = c0 & 0x07u;
		}
		if (len == 1 || len > s.size() - pos)
		{
			cp = 0xFFFDu;
			pos += 1;
			return 1;
		}
		for (size_t k = 1; k < len; ++k)
		{
			unsigned char ck = static_cast<unsigned char>(s[pos + k]);
			if ((ck & 0xC0u) != 0x80u)
			{
				cp = 0xFFFDu;
				pos += 1;
				return 1;
			}
			val = (val << 6u) | (ck & 0x3Fu);
		}
		cp = val;
		pos += len;
		return len;
	}

	std::vector<uint32_t> extractUtf8Codepoints(const std::string& s)
	{
		std::vector<uint32_t> cps;
		cps.reserve(s.size());
		size_t pos = 0;
		while (pos < s.size())
		{
			uint32_t cp = 0;
			decodeUtf8Next(s, pos, cp);
			cps.push_back(cp);
		}
		return cps;
	}

	bool isWhitespaceCodepoint(uint32_t cp)
	{
		return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r' || cp == 0x00A0u || cp == 0x3000u;
	}

	bool isControlOrPuaCodepoint(uint32_t cp)
	{
		return cp < 0x20u || cp == 0x7Fu || (cp >= 0xE000u && cp <= 0xF8FFu);
	}

	bool isCjkOrHangulCodepoint(uint32_t cp)
	{
		return (cp >= 0x4E00u && cp <= 0x9FFFu) ||
		       (cp >= 0x3400u && cp <= 0x4DBFu) ||
		       (cp >= 0x20000u && cp <= 0x2A6DFu) ||
		       (cp >= 0xF900u && cp <= 0xFAFFu) ||
		       (cp >= 0x3040u && cp <= 0x30FFu) ||
		       (cp >= 0xAC00u && cp <= 0xD7AFu);
	}

	double estimateGlyphAdvanceHundredths(uint32_t cp)
	{
		if (isCjkOrHangulCodepoint(cp))
			return 100.0;
		if (cp == ' ' || cp == '\t')
			return 26.0;
		if (cp == 'i' || cp == 'l' || cp == 'I' || cp == 'j' || cp == '.' || cp == ',' ||
		    cp == ';' || cp == ':' || cp == '!' || cp == '\'' || cp == '"' ||
		    cp == '(' || cp == ')' || cp == '[' || cp == ']' || cp == '|')
			return 28.0;
		if (cp == 'f' || cp == 'r' || cp == 't' || cp == '-')
			return 34.0;
		if (cp == 'm' || cp == 'w' || cp == 'M' || cp == 'W')
			return 84.0;
		if (cp >= 'A' && cp <= 'Z')
			return 64.0;
		return 50.0;
	}

	bool isAllDigitsAscii(const std::string& s)
	{
		if (s.empty())
			return false;
		for (size_t i = 0; i < s.size(); ++i)
		{
			if (s[i] < '0' || s[i] > '9')
				return false;
		}
		return true;
	}

	std::vector<XpsGlyphSpec> parseXpsIndices(const std::string& idx_str)
	{
		std::vector<XpsGlyphSpec> specs;
		if (idx_str.empty())
			return specs;
		size_t pos = 0;
		while (pos <= idx_str.size())
		{
			size_t semi = idx_str.find(';', pos);
			std::string item = (semi == std::string::npos)
				? idx_str.substr(pos)
				: idx_str.substr(pos, semi - pos);
			item = trimAscii(item);

			XpsGlyphSpec spec;
			if (!item.empty())
			{
				size_t s_off = 0;
				if (item[0] == '(')
				{
					size_t closep = item.find(')');
					if (closep != std::string::npos)
					{
						std::string cluster = item.substr(1, closep - 1);
						size_t colon = cluster.find(':');
						if (colon != std::string::npos)
						{
							spec.cp_cnt = parsePositiveIntOr(cluster.substr(0, colon), 1);
							spec.gl_cnt = parsePositiveIntOr(cluster.substr(colon + 1), 1);
						}
						else
						{
							spec.cp_cnt = parsePositiveIntOr(cluster, 1);
						}
						s_off = closep + 1;
					}
				}
				std::string rem = item.substr(s_off);
				size_t comma1 = rem.find(',');
				spec.gid = trimAscii((comma1 == std::string::npos) ? rem : rem.substr(0, comma1));
				spec.has_numeric_gid = isAllDigitsAscii(spec.gid);
				if (comma1 != std::string::npos)
				{
					size_t comma2 = rem.find(',', comma1 + 1);
					std::string adv_str = trimAscii((comma2 == std::string::npos)
						? rem.substr(comma1 + 1)
						: rem.substr(comma1 + 1, comma2 - comma1 - 1));
					if (!adv_str.empty())
					{
						char* endp = NULL;
						double val = std::strtod(adv_str.c_str(), &endp);
						if (endp != adv_str.c_str() && std::isfinite(val) && val >= 0.0 && val <= 10000.0)
						{
							spec.adv = val;
							spec.has_adv = true;
						}
					}
				}
			}
			specs.push_back(spec);
			if (semi == std::string::npos)
				break;
			pos = semi + 1;
		}
		return specs;
	}

	double computeGlyphRunWidth(const std::vector<uint32_t>& cps,
	                            const std::vector<XpsGlyphSpec>& specs,
	                            double eff_x_em)
	{
		if (cps.empty())
			return 0.0;
		double total_hundredths = 0.0;
		if (!specs.empty())
		{
			size_t cp_idx = 0;
			for (size_t gi = 0; gi < specs.size(); ++gi)
			{
				if (specs[gi].has_adv)
				{
					total_hundredths += specs[gi].adv;
				}
				else
				{
					uint32_t cp = (cp_idx < cps.size()) ? cps[cp_idx] : static_cast<uint32_t>('a');
					total_hundredths += estimateGlyphAdvanceHundredths(cp);
				}
				cp_idx += static_cast<size_t>(specs[gi].cp_cnt > 0 ? specs[gi].cp_cnt : 1);
			}
		}
		else
		{
			for (size_t i = 0; i < cps.size(); ++i)
				total_hundredths += estimateGlyphAdvanceHundredths(cps[i]);
		}
		return (total_hundredths / 100.0) * eff_x_em;
	}

	void collectPageGlyphStats(const std::vector<XpsTextFragment>& frags,
	                           std::map<std::pair<std::string, std::string>, std::pair<double, size_t> >& glyph_stats)
	{
		for (size_t fi = 0; fi < frags.size(); ++fi)
		{
			const XpsTextFragment& f = frags[fi];
			if (f.font_uri.empty() || f.glyph_specs.empty())
				continue;
			std::vector<uint32_t> cps = extractUtf8Codepoints(f.text);
			if (cps.size() != f.glyph_specs.size())
				continue;
			for (size_t i = 0; i < cps.size(); ++i)
			{
				const XpsGlyphSpec& sp = f.glyph_specs[i];
				if (!sp.has_adv || sp.adv <= 5.0 || !sp.has_numeric_gid || sp.cp_cnt != 1 || sp.gl_cnt != 1)
					continue;
				if (isWhitespaceCodepoint(cps[i]) || isControlOrPuaCodepoint(cps[i]))
					continue;
				std::pair<std::string, std::string> key(f.font_uri, sp.gid);
				std::map<std::pair<std::string, std::string>, std::pair<double, size_t> >::iterator it = glyph_stats.find(key);
				if (it == glyph_stats.end())
				{
					glyph_stats[key] = std::make_pair(sp.adv, static_cast<size_t>(1));
				}
				else
				{
					if (sp.adv < it->second.first)
						it->second.first = sp.adv;
					it->second.second += 1;
				}
			}
		}
	}

	bool shouldInsertOmittedSpaceAfterGlyph(uint32_t cur_cp,
	                                        uint32_t next_cp,
	                                        const std::string& font_uri,
	                                        const XpsGlyphSpec& sp,
	                                        const std::map<std::pair<std::string, std::string>, std::pair<double, size_t> >& glyph_stats)
	{
		if (!sp.has_adv || !sp.has_numeric_gid || sp.cp_cnt != 1 || sp.gl_cnt != 1)
			return false;
		if (isWhitespaceCodepoint(cur_cp) || isWhitespaceCodepoint(next_cp))
			return false;
		if (isControlOrPuaCodepoint(cur_cp) || isControlOrPuaCodepoint(next_cp))
			return false;
		if (isCjkOrHangulCodepoint(cur_cp) || isCjkOrHangulCodepoint(next_cp))
			return false;

		std::map<std::pair<std::string, std::string>, std::pair<double, size_t> >::const_iterator it =
			glyph_stats.find(std::make_pair(font_uri, sp.gid));
		if (it != glyph_stats.end() && it->second.second >= 2)
		{
			double min_adv = it->second.first;
			return (sp.adv - min_adv) >= 18.0 && sp.adv >= min_adv * 1.28;
		}
		if (cur_cp == 'i' || cur_cp == 'l' || cur_cp == 'I' ||
		    cur_cp == '.' || cur_cp == ',' || cur_cp == ';' || cur_cp == ':' || cur_cp == '!')
			return sp.adv >= 48.0;
		if (cur_cp == 'f' || cur_cp == 'j' || cur_cp == 'r' || cur_cp == 't')
			return sp.adv >= 54.0;
		if (cur_cp >= '0' && cur_cp <= '9')
			return sp.adv >= 82.0;
		if (cur_cp >= 'a' && cur_cp <= 'z' && cur_cp != 'm' && cur_cp != 'w')
			return sp.adv >= 72.0;
		if (cur_cp >= 'A' && cur_cp <= 'Z')
			return sp.adv >= 102.0;
		return false;
	}

	void reconstructOmittedSpacesInFragments(
		std::vector<XpsTextFragment>& frags,
		std::map<std::pair<std::string, std::string>, std::pair<double, size_t> >& glyph_stats)
	{
		collectPageGlyphStats(frags, glyph_stats);
		for (size_t fi = 0; fi < frags.size(); ++fi)
		{
			XpsTextFragment& f = frags[fi];
			if (f.font_uri.empty() || f.glyph_specs.empty())
				continue;
			// Only infer intra-run spaces when the driver omitted explicit ASCII spaces in UnicodeString
			if (f.text.find(' ') != std::string::npos)
			{
				f.glyph_specs.clear();
				continue;
			}
			std::vector<uint32_t> cps = extractUtf8Codepoints(f.text);
			if (cps.size() == f.glyph_specs.size() && cps.size() >= 2)
			{
				std::string rebuilt;
				rebuilt.reserve(f.text.size() + 16);
				for (size_t i = 0; i < cps.size(); ++i)
				{
					appendUtf8Codepoint(cps[i], rebuilt);
					if (i + 1 < cps.size() &&
					    shouldInsertOmittedSpaceAfterGlyph(cps[i], cps[i + 1], f.font_uri, f.glyph_specs[i], glyph_stats))
					{
						rebuilt.push_back(' ');
					}
				}
				f.text.swap(rebuilt);
			}
			f.glyph_specs.clear();
		}
	}

	bool endsWithWhitespace(const std::string& s)
	{
		if (s.empty())
			return false;
		unsigned char c = static_cast<unsigned char>(s[s.size() - 1]);
		return c == ' ' || c == '\t' || c == '\n' || c == '\r';
	}

	bool startsWithWhitespace(const std::string& s)
	{
		if (s.empty())
			return false;
		unsigned char c = static_cast<unsigned char>(s[0]);
		return c == ' ' || c == '\t' || c == '\n' || c == '\r';
	}

	bool isOnlySpaces(const std::string& s)
	{
		for (size_t i = 0; i < s.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(s[i]);
			if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
				return false;
		}
		return true;
	}

	int hexVal(char c)
	{
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
		if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
		return -1;
	}

	std::string unescapeXpsPartUri(const std::string& raw_uri)
	{
		std::string out;
		out.reserve(raw_uri.size());
		for (size_t i = 0; i < raw_uri.size(); ++i)
		{
			char ch = raw_uri[i];
			if (ch == '\\')
			{
				out.push_back('/');
			}
			else if (ch == '%' && i + 2 < raw_uri.size())
			{
				int hi = hexVal(raw_uri[i + 1]);
				int lo = hexVal(raw_uri[i + 2]);
				if (hi >= 0 && lo >= 0)
				{
					unsigned char byte = static_cast<unsigned char>((hi << 4) | lo);
					if (byte != '\0')
						out.push_back(static_cast<char>(byte));
					i += 2;
					continue;
				}
				out.push_back(ch);
			}
			else
			{
				out.push_back(ch);
			}
		}
		return out;
	}

	std::string resolveXpsPartPath(const std::string& base_dir, const std::string& uri)
	{
		size_t frag_pos = uri.find('#');
		std::string clean_uri = (frag_pos != std::string::npos) ? uri.substr(0, frag_pos) : uri;
		return resolveZipPath(base_dir, unescapeXpsPartUri(clean_uri));
	}

	bool isSupportedXpsMceNamespace(const std::string& href)
	{
		return href == "http://schemas.microsoft.com/xps/2005/06" ||
		       href == "http://schemas.openxps.org/oxps/v1.0";
	}

	xmlNodePtr selectMceAlternateBranch(xmlNodePtr alt_node)
	{
		if (!alt_node)
			return NULL;
		xmlNodePtr fallback = NULL;
		for (xmlNodePtr ch = alt_node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string cname = xmlLocalName(ch);
			if (cname == "Choice")
			{
				std::string req = trimAscii(xmlAttrValue(ch, "Requires"));
				bool all_supported = !req.empty();
				std::istringstream iss(req);
				std::string prefix;
				while (iss >> prefix)
				{
					xmlNsPtr ns = xmlSearchNs(ch->doc, ch, reinterpret_cast<const xmlChar*>(prefix.c_str()));
					if (!ns || !ns->href || !isSupportedXpsMceNamespace(reinterpret_cast<const char*>(ns->href)))
					{
						all_supported = false;
						break;
					}
				}
				if (all_supported)
					return ch;
			}
			else if (cname == "Fallback" && !fallback)
			{
				fallback = ch;
			}
		}
		return fallback;
	}

	std::string decodeXpsUnicodeString(const std::string& raw)
	{
		// ECMA-388 / MS-XPS §5.1.2: leading "{}" escapes strings beginning with '{'
		if (raw.size() >= 2 && raw[0] == '{' && raw[1] == '}')
			return raw.substr(2);
		return raw;
	}

	std::string extractImageSourceUri(const std::string& raw_attr)
	{
		std::string s = trimAscii(raw_attr);
		if (s.empty())
			return "";
		// Handle ECMA-388 "{ColorConvertedBitmap <imageUri> <iccProfileUri>}" markup extension
		if (s[0] == '{')
		{
			size_t sp = s.find(' ');
			if (sp == std::string::npos)
				return "";
			std::string rest = trimAscii(s.substr(sp + 1));
			size_t end_tok = rest.find_first_of(" \t\r\n}");
			if (end_tok != std::string::npos)
				rest.resize(end_tok);
			return rest;
		}
		return s;
	}

	std::string relsPathForPart(const std::string& part_path)
	{
		std::string norm = normalizeZipPath(part_path);
		if (norm.empty())
			return "_rels/.rels";
		size_t slash = norm.find_last_of('/');
		if (slash == std::string::npos)
			return "_rels/" + norm + ".rels";
		return norm.substr(0, slash + 1) + "_rels/" + norm.substr(slash + 1) + ".rels";
	}

	std::string formatXpsLayoutLines(std::vector<XpsTextFragment>& frags, const FormattingStyle& formatting)
	{
		if (frags.empty())
			return "";

		std::sort(frags.begin(), frags.end(), [](const XpsTextFragment& a, const XpsTextFragment& b) {
			if (std::abs(a.py - b.py) > 0.05)
				return a.py < b.py;
			if (std::abs(a.px - b.px) > 0.05)
				return a.px < b.px;
			return a.seq < b.seq;
		});

		std::vector<XpsVisualLine> lines;
		for (size_t i = 0; i < frags.size(); ++i)
		{
			const XpsTextFragment& f = frags[i];
			if (f.text.empty())
				continue;

			int target_idx = -1;
			double best_dy = 1e9;
			for (int k = static_cast<int>(lines.size()) - 1; k >= 0; --k)
			{
				double dy = std::abs(f.py - lines[k].anchor_y);
				double tol = std::max(2.0, 0.45 * std::min(f.font_size, lines[k].anchor_sz));
				if (dy <= tol && dy < best_dy)
				{
					best_dy = dy;
					target_idx = k;
				}
				if (f.py - lines[k].anchor_y > std::max(16.0, 2.0 * f.font_size))
					break;
			}
			if (target_idx >= 0)
			{
				lines[target_idx].frags.push_back(f);
				if (f.is_rtl)
					lines[target_idx].has_rtl = true;
			}
			else
			{
				XpsVisualLine vl;
				vl.anchor_y = f.py;
				vl.anchor_sz = f.font_size;
				vl.has_rtl = f.is_rtl;
				vl.frags.push_back(f);
				lines.push_back(vl);
			}
		}

		std::string out;
		for (size_t li = 0; li < lines.size(); ++li)
		{
			std::vector<XpsTextFragment>& row = lines[li].frags;
			if (lines[li].has_rtl)
			{
				// Preserve logical stream order on RTL rows so right-to-left Arabic/Hebrew runs stay intact
				std::sort(row.begin(), row.end(), [](const XpsTextFragment& a, const XpsTextFragment& b) {
					return a.seq < b.seq;
				});
			}
			else
			{
				std::sort(row.begin(), row.end(), [](const XpsTextFragment& a, const XpsTextFragment& b) {
					if (std::abs(a.px - b.px) > 0.1)
						return a.px < b.px;
					return a.seq < b.seq;
				});
			}

			std::string line_str;
			double prev_px = 0.0;
			double prev_w = 0.0;
			double prev_end = -1e9;
			double prev_sz = lines[li].anchor_sz;
			bool has_prev = false;
			for (size_t fi = 0; fi < row.size(); ++fi)
			{
				const XpsTextFragment& rf = row[fi];
				double rf_w = std::max(0.0, rf.end_px - rf.px);
				if (has_prev && !endsWithWhitespace(line_str) && !startsWithWhitespace(rf.text))
				{
					double unit = std::max(4.0, std::min(prev_sz, rf.font_size));
					if (!lines[li].has_rtl || rf.px >= prev_px)
					{
						double gap = rf.px - prev_end;
						if (gap > unit * 2.0 && formatting.table_style != TABLE_STYLE_ONE_COL && !formatting.compact_whitespace)
							line_str += '\t';
						else if (gap > unit * 0.16)
							line_str += ' ';
					}
					else
					{
						double gap = (prev_px - prev_w) - rf.px;
						if (gap > unit * 0.18)
							line_str += ' ';
					}
				}
				if (!(isOnlySpaces(rf.text) && has_prev && endsWithWhitespace(line_str)))
					line_str += rf.text;
				if (!has_prev || rf.end_px > prev_end)
					prev_end = rf.end_px;
				prev_px = rf.px;
				prev_w = rf_w;
				prev_sz = rf.font_size;
				has_prev = true;
			}

			if (!line_str.empty() && !isOnlySpaces(line_str))
			{
				if (!out.empty())
				{
					out += '\n';
					if (!formatting.compact_whitespace && li > 0)
					{
						double vgap = lines[li].anchor_y - lines[li - 1].anchor_y;
						double lsz = std::max(6.0, std::min(lines[li].anchor_sz, lines[li - 1].anchor_sz));
						if (vgap > lsz * 2.0)
							out += '\n';
					}
				}
				out += line_str;
			}
		}
		if (!out.empty())
			out += '\n';
		return out;
	}
} // namespace

struct XPSParser::Implementation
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

	bool readNormalizedXml(DocToTextUnzip& zipfile,
	                       const std::string& entry_path,
	                       std::string& out_utf8_xml,
	                       bool& out_encrypted) const
	{
		std::string raw;
		if (!readZipEntryBounded(zipfile, entry_path, m_has_password, m_password, kMaxXpsXmlBytes, raw, out_encrypted))
			return false;
		out_utf8_xml = normalizeXpsXmlEncoding(raw);
		return !out_utf8_xml.empty();
	}

	bool parseRootRelationships(DocToTextUnzip& zipfile,
	                            std::string& out_fdseq_target,
	                            std::string& out_core_props_target,
	                            bool& out_encrypted) const
	{
		out_fdseq_target.clear();
		out_core_props_target.clear();
		std::string rels_xml;
		if (!readNormalizedXml(zipfile, "_rels/.rels", rels_xml, out_encrypted))
			return false;
		XmlDocGuard doc(parseXmlBuffer(rels_xml, PARSE_XML, m_manage_xml_parser));
		xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
		if (!root)
			return false;
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "Relationship")
				continue;
			std::string type = xmlAttrValue(ch, "Type");
			std::string target = xmlAttrValue(ch, "Target");
			if (target.empty())
				continue;
			if (endsWithIgnoreCase(type, "/fixedrepresentation") && out_fdseq_target.empty())
				out_fdseq_target = resolveXpsPartPath("", target);
			else if (endsWithIgnoreCase(type, "/metadata/core-properties") && out_core_props_target.empty())
				out_core_props_target = resolveXpsPartPath("", target);
		}
		return !out_fdseq_target.empty() || !out_core_props_target.empty();
	}

	bool checkContentTypesHasXps(DocToTextUnzip& zipfile, bool& out_encrypted) const
	{
		std::string ct_xml;
		if (!readNormalizedXml(zipfile, "[Content_Types].xml", ct_xml, out_encrypted))
			return false;
		std::string lower = toLowerAscii(ct_xml);
		return lower.find("vnd.ms-package.xps-fixeddocumentsequence+xml") != std::string::npos ||
		       lower.find("vnd.ms-package.xps-fixeddocument+xml") != std::string::npos ||
		       lower.find("vnd.ms-package.xps-fixedpage+xml") != std::string::npos ||
		       lower.find("vnd.ms-xpsdocument") != std::string::npos ||
		       lower.find("application/oxps") != std::string::npos ||
		       lower.find("openxps") != std::string::npos;
	}

	std::string resolveFdseqPath(DocToTextUnzip& zipfile, bool& out_encrypted) const
	{
		std::string rel_fdseq;
		std::string rel_core;
		parseRootRelationships(zipfile, rel_fdseq, rel_core, out_encrypted);
		if (!rel_fdseq.empty())
		{
			std::string actual;
			if (findZipEntryCaseInsensitive(zipfile, rel_fdseq, actual))
				return actual;
			return rel_fdseq;
		}
		const char* candidates[] = {"FixedDocSeq.fdseq", "FixedDocumentSequence.fdseq"};
		for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i)
		{
			std::string actual;
			if (findZipEntryCaseInsensitive(zipfile, candidates[i], actual))
				return actual;
		}
		std::vector<std::string> files;
		if (zipfile.getFileList(files))
		{
			std::sort(files.begin(), files.end());
			for (size_t i = 0; i < files.size(); ++i)
			{
				if (endsWithIgnoreCase(files[i], ".fdseq"))
					return files[i];
			}
		}
		return "";
	}

	std::vector<std::string> collectDocumentPaths(DocToTextUnzip& zipfile,
	                                              const std::string& fdseq_path,
	                                              XmlParseMode mode,
	                                              bool& out_encrypted) const
	{
		std::vector<std::string> docs;
		std::set<std::string> seen;
		if (!fdseq_path.empty())
		{
			std::string fdseq_xml;
			bool enc = false;
			if (readNormalizedXml(zipfile, fdseq_path, fdseq_xml, enc))
			{
				XmlDocGuard doc(parseXmlBuffer(fdseq_xml, mode, m_manage_xml_parser));
				xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
				std::string base_dir = dirOfZipPath(fdseq_path);
				for (xmlNodePtr ch = root ? root->children : NULL; ch != NULL; ch = ch->next)
				{
					if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "DocumentReference")
						continue;
					std::string src = trimAscii(xmlAttrValue(ch, "Source"));
					if (src.empty())
						continue;
					std::string resolved = resolveXpsPartPath(base_dir, src);
					if (!resolved.empty() && seen.insert(toLowerAscii(resolved)).second)
					{
						docs.push_back(resolved);
						if (docs.size() >= kMaxXpsDocuments)
							break;
					}
				}
			}
			else if (enc)
			{
				out_encrypted = true;
			}
		}
		if (docs.empty() && !out_encrypted)
		{
			std::vector<std::string> files;
			if (zipfile.getFileList(files))
			{
				std::sort(files.begin(), files.end());
				for (size_t i = 0; i < files.size(); ++i)
				{
					if (endsWithIgnoreCase(files[i], ".fdoc") && seen.insert(toLowerAscii(files[i])).second)
					{
						docs.push_back(files[i]);
						if (docs.size() >= kMaxXpsDocuments)
							break;
					}
				}
			}
		}
		return docs;
	}

	std::vector<std::string> collectPagePaths(DocToTextUnzip& zipfile,
	                                          const std::vector<std::string>& doc_paths,
	                                          XmlParseMode mode,
	                                          bool& out_encrypted) const
	{
		std::vector<std::string> pages;
		std::set<std::string> seen;
		for (size_t di = 0; di < doc_paths.size(); ++di)
		{
			std::string fdoc_xml;
			bool enc = false;
			if (!readNormalizedXml(zipfile, doc_paths[di], fdoc_xml, enc))
			{
				if (enc)
					out_encrypted = true;
				continue;
			}
			XmlDocGuard doc(parseXmlBuffer(fdoc_xml, mode, m_manage_xml_parser));
			xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
			std::string base_dir = dirOfZipPath(doc_paths[di]);
			for (xmlNodePtr ch = root ? root->children : NULL; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "PageContent")
					continue;
				std::string src = trimAscii(xmlAttrValue(ch, "Source"));
				if (src.empty())
					continue;
				std::string resolved = resolveXpsPartPath(base_dir, src);
				if (!resolved.empty() && seen.insert(toLowerAscii(resolved)).second)
				{
					pages.push_back(resolved);
					if (pages.size() >= kMaxXpsPages)
						return pages;
				}
			}
		}
		if (pages.empty() && !out_encrypted)
		{
			std::vector<std::string> files;
			if (zipfile.getFileList(files))
			{
				std::sort(files.begin(), files.end());
				for (size_t i = 0; i < files.size(); ++i)
				{
					if (endsWithIgnoreCase(files[i], ".fpage") && seen.insert(toLowerAscii(files[i])).second)
					{
						pages.push_back(files[i]);
						if (pages.size() >= kMaxXpsPages)
							break;
					}
				}
			}
		}
		return pages;
	}

	Matrix2D readRenderTransform(xmlNodePtr elem) const
	{
		std::string rt_attr = xmlAttrValue(elem, "RenderTransform");
		if (!rt_attr.empty())
			return parseXpsMatrix(rt_attr);
		std::string tag = xmlLocalName(elem);
		std::string prop_name = tag + ".RenderTransform";
		for (xmlNodePtr ch = elem->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			if (xmlLocalName(ch) == prop_name)
			{
				for (xmlNodePtr m = ch->children; m != NULL; m = m->next)
				{
					if (m->type != XML_ELEMENT_NODE)
						continue;
					std::string mn = xmlLocalName(m);
					if (mn == "MatrixTransform")
						return parseXpsMatrix(xmlAttrValue(m, "Matrix"));
					if (mn == "TransformGroup")
					{
						Matrix2D grp;
						for (xmlNodePtr gm = m->children; gm != NULL; gm = gm->next)
						{
							if (gm->type == XML_ELEMENT_NODE && xmlLocalName(gm) == "MatrixTransform")
								grp = grp.multiply(parseXpsMatrix(xmlAttrValue(gm, "Matrix")));
						}
						return grp;
					}
				}
			}
		}
		return Matrix2D();
	}

	std::string collectSubtreeGlyphText(xmlNodePtr node, int depth = 0) const
	{
		if (!node || depth > 16)
			return "";
		std::string node_name = xmlLocalName(node);
		if (node_name == "AlternateContent")
		{
			xmlNodePtr chosen = selectMceAlternateBranch(node);
			return chosen ? collectSubtreeGlyphText(chosen, depth + 1) : "";
		}
		std::string acc;
		if (node_name == "Glyphs")
		{
			std::string u = decodeXpsUnicodeString(xmlAttrValue(node, "UnicodeString"));
			if (!u.empty())
				acc += u;
		}
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string sub = collectSubtreeGlyphText(ch, depth + 1);
			if (!sub.empty())
			{
				if (!acc.empty() && !endsWithWhitespace(acc) && !startsWithWhitespace(sub))
					acc += ' ';
				acc += sub;
			}
		}
		return acc;
	}

	bool invokeImageOcr(DocToTextUnzip& zipfile,
	                    const std::string& resolved_path,
	                    const FormattingStyle& formatting,
	                    double anchor_x,
	                    double anchor_y,
	                    std::set<std::string>& seen_images,
	                    std::vector<XpsTextFragment>& out_frags,
	                    size_t& seq_counter,
	                    bool& out_encrypted) const
	{
		if (resolved_path.empty())
			return false;
		std::string actual;
		if (!findZipEntryCaseInsensitive(zipfile, resolved_path, actual))
			return false;
		if (!m_image_callback || !formatting.parse_document_images)
			return true;
		std::string key = toLowerAscii(actual);
		if (!seen_images.insert(key).second)
			return true;

		std::string img_bytes;
		bool img_enc = false;
		if (readZipEntryBounded(zipfile, actual, m_has_password, m_password, kMaxXpsImageBytes, img_bytes, img_enc) &&
		    !img_bytes.empty())
		{
			std::string ocr = trimAscii(m_image_callback(actual, img_bytes.data(), img_bytes.size(), m_image_user_data));
			if (!ocr.empty())
			{
				XpsTextFragment frag;
				frag.px = anchor_x;
				frag.py = anchor_y;
				frag.end_px = anchor_x + 200.0;
				frag.font_size = 12.0;
				frag.seq = seq_counter++;
				frag.is_rtl = false;
				frag.text = ocr;
				out_frags.push_back(frag);
			}
		}
		else if (img_enc)
		{
			out_encrypted = true;
		}
		return true;
	}

	void traverseFixedPageNode(xmlNodePtr node,
	                           DocToTextUnzip& zipfile,
	                           const std::string& page_dir,
	                           const FormattingStyle& formatting,
	                           const Matrix2D& parent_mat,
	                           std::vector<XpsTextFragment>& out_frags,
	                           std::vector<Link>& out_links,
	                           std::set<std::string>& seen_images,
	                           bool& page_had_image_brush,
	                           size_t& seq_counter,
	                           bool& out_encrypted,
	                           int depth = 0) const
	{
		if (!node || depth > 32)
			return;

		std::string name = xmlLocalName(node);
		Matrix2D cur_mat = parent_mat;
		if (name == "Canvas" || name == "Glyphs" || name == "Path" || name == "FixedPage")
			cur_mat = parent_mat.multiply(readRenderTransform(node));

		std::string nav_uri = trimAscii(xmlAttrValue(node, "FixedPage.NavigateUri"));
		if (nav_uri.empty())
			nav_uri = trimAscii(xmlAttrValue(node, "NavigateUri"));
		if (!nav_uri.empty())
		{
			std::string ltext = trimAscii(collectSubtreeGlyphText(node));
			if (ltext.empty())
				ltext = nav_uri;
			out_links.push_back(Link(nav_uri, ltext, 0));
		}

		if (name == "AlternateContent")
		{
			xmlNodePtr chosen = selectMceAlternateBranch(node);
			if (chosen)
			{
				for (xmlNodePtr ch = chosen->children; ch != NULL; ch = ch->next)
				{
					if (ch->type != XML_ELEMENT_NODE)
						continue;
					traverseFixedPageNode(ch, zipfile, page_dir, formatting, cur_mat, out_frags, out_links,
					                      seen_images, page_had_image_brush, seq_counter, out_encrypted, depth + 1);
				}
			}
			return;
		}

		if (name == "Glyphs")
		{
			std::string raw_u = decodeXpsUnicodeString(xmlAttrValue(node, "UnicodeString"));
			if (!raw_u.empty())
			{
				double ox = parseDoubleOr(xmlAttrValue(node, "OriginX"), 0.0);
				double oy = parseDoubleOr(xmlAttrValue(node, "OriginY"), 0.0);
				double em = parseDoubleOr(xmlAttrValue(node, "FontRenderingEmSize"), 12.0);
				if (em <= 0.0)
					em = 12.0;

				double px = 0.0, py = 0.0;
				cur_mat.transform(ox, oy, px, py);
				double scale_x = std::sqrt(cur_mat.a * cur_mat.a + cur_mat.b * cur_mat.b);
				double scale_y = std::sqrt(cur_mat.c * cur_mat.c + cur_mat.d * cur_mat.d);
				double eff_sz = (scale_y > 1e-6) ? (em * scale_y) : em;
				double eff_x_sz = (scale_x > 1e-6) ? (em * scale_x) : eff_sz;

				const std::string bidi_str = xmlAttrValue(node, "BidiLevel");
				char* bidi_end = NULL;
				long bidi = bidi_str.empty() ? 0L : std::strtol(bidi_str.c_str(), &bidi_end, 10);
				bool is_rtl = (bidi_end != bidi_str.c_str()) && ((bidi % 2L) != 0L);
				std::vector<uint32_t> cps = extractUtf8Codepoints(raw_u);
				std::vector<XpsGlyphSpec> specs = parseXpsIndices(xmlAttrValue(node, "Indices"));
				double est_w = computeGlyphRunWidth(cps, specs, eff_x_sz);

				XpsTextFragment frag;
				frag.px = px;
				frag.py = py;
				frag.end_px = px + est_w;
				frag.font_size = eff_sz;
				frag.seq = seq_counter++;
				frag.is_rtl = is_rtl;
				frag.font_uri = xmlAttrValue(node, "FontUri");
				if (raw_u.find(' ') == std::string::npos)
					frag.glyph_specs.swap(specs);
				frag.text = raw_u;
				out_frags.push_back(frag);
			}
		}
		else if (name == "ImageBrush")
		{
			std::string img_src = extractImageSourceUri(xmlAttrValue(node, "ImageSource"));
			if (!img_src.empty())
			{
				std::string resolved = resolveXpsPartPath(page_dir, img_src);
				double ix = 0.0, iy = 10000.0;
				cur_mat.transform(0.0, 0.0, ix, iy);
				// Anchor OCR text at cur_mat origin if translated into page space, else append after glyphs
				if (std::abs(iy) < 1e-6 && std::abs(ix) < 1e-6)
					iy = 10000.0 + static_cast<double>(seq_counter);
				if (invokeImageOcr(zipfile, resolved, formatting, ix, iy, seen_images, out_frags, seq_counter, out_encrypted))
					page_had_image_brush = true;
			}
		}

		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			traverseFixedPageNode(ch, zipfile, page_dir, formatting, cur_mat, out_frags, out_links,
			                      seen_images, page_had_image_brush, seq_counter, out_encrypted, depth + 1);
		}
	}

	void ocrPageRelsFallbackImages(DocToTextUnzip& zipfile,
	                               const std::string& fpage_path,
	                               const FormattingStyle& formatting,
	                               std::set<std::string>& seen_images,
	                               std::vector<XpsTextFragment>& out_frags,
	                               size_t& seq_counter,
	                               bool& out_encrypted) const
	{
		if (!m_image_callback || !formatting.parse_document_images)
			return;
		std::string rels = relsPathForPart(fpage_path);
		std::string rxml;
		bool r_enc = false;
		if (!readNormalizedXml(zipfile, rels, rxml, r_enc))
		{
			if (r_enc)
				out_encrypted = true;
			return;
		}
		XmlDocGuard doc(parseXmlBuffer(rxml, PARSE_XML, m_manage_xml_parser));
		xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
		if (!root)
			return;
		std::string page_dir = dirOfZipPath(fpage_path);
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "Relationship")
				continue;
			std::string type = xmlAttrValue(ch, "Type");
			std::string target = xmlAttrValue(ch, "Target");
			if (target.empty())
				continue;
			if (!endsWithIgnoreCase(type, "/required-resource") && !endsWithIgnoreCase(type, "/image"))
				continue;
			if (!isRasterImageExt(target))
				continue;
			std::string resolved = resolveXpsPartPath(page_dir, target);
			invokeImageOcr(zipfile, resolved, formatting, 0.0, 10000.0 + static_cast<double>(seq_counter),
			               seen_images, out_frags, seq_counter, out_encrypted);
		}
	}
};

XPSParser::XPSParser(const std::string& file_name)
{
	impl = new Implementation();
	impl->m_file_name = file_name;
}

XPSParser::XPSParser(const char* buffer, size_t size)
{
	impl = new Implementation();
	impl->m_file_name = "Memory buffer";
	impl->m_buffer = buffer;
	impl->m_buffer_size = size;
}

XPSParser::~XPSParser()
{
	delete impl;
}

void XPSParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void XPSParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void XPSParser::setManageXmlParser(bool manage)
{
	impl->m_manage_xml_parser = manage;
}

void XPSParser::setImageParserCallback(ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void XPSParser::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

bool XPSParser::isXPS()
{
	impl->m_error = false;
	impl->m_encrypted = false;

	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
		return false;

	bool enc = false;
	std::string fdseq;
	std::string core;
	impl->parseRootRelationships(zipfile, fdseq, core, enc);
	if (!fdseq.empty())
	{
		zipfile.close();
		return true;
	}

	if (impl->checkContentTypesHasXps(zipfile, enc))
	{
		zipfile.close();
		return true;
	}

	std::vector<std::string> files;
	if (zipfile.getFileList(files))
	{
		for (size_t i = 0; i < files.size(); ++i)
		{
			if (endsWithIgnoreCase(files[i], ".fdseq") ||
			    endsWithIgnoreCase(files[i], ".fdoc") ||
			    endsWithIgnoreCase(files[i], ".fpage"))
			{
				zipfile.close();
				return true;
			}
		}
	}

	zipfile.close();
	// Do not leave m_encrypted set when a non-XPS encrypted ZIP (e.g. encrypted .docx) is probed
	impl->m_encrypted = false;
	return false;
}

bool XPSParser::isEncryptedFile()
{
	bool is_xps = isXPS();
	if (impl->m_encrypted)
		return true;
	if (!is_xps)
		return false;
	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
		return false;
	if (!zipfile.hasEncryptedEntries())
	{
		zipfile.close();
		return false;
	}
	std::vector<std::string> files;
	zipfile.getFileList(files);
	for (size_t i = 0; i < files.size(); ++i)
	{
		if (zipfile.isEncryptedEntry(files[i]))
		{
			std::string dummy;
			bool e = false;
			if (!readZipEntryAuto(zipfile, files[i], impl->m_has_password, impl->m_password, dummy, e, 1) && e)
			{
				zipfile.close();
				return true;
			}
		}
	}
	zipfile.close();
	return false;
}

void XPSParser::getLinks(std::vector<Link>& links)
{
	links = impl->m_links;
}

std::string XPSParser::plainText(XmlParseMode mode, FormattingStyle& formatting)
{
	impl->m_error = false;
	impl->m_encrypted = false;
	impl->m_links.clear();

	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
	{
		impl->m_error = true;
		return "";
	}

	bool enc = false;
	std::string fdseq_path = impl->resolveFdseqPath(zipfile, enc);
	std::vector<std::string> doc_paths = impl->collectDocumentPaths(zipfile, fdseq_path, mode, enc);
	std::vector<std::string> page_paths = impl->collectPagePaths(zipfile, doc_paths, mode, enc);

	if (enc)
	{
		impl->m_encrypted = true;
		impl->m_error = true;
		zipfile.close();
		return "";
	}

	if (page_paths.empty())
	{
		impl->m_error = true;
		zipfile.close();
		return "";
	}

	std::string total_text;
	std::set<std::string> seen_images;
	std::map<std::pair<std::string, std::string>, std::pair<double, size_t> > doc_glyph_stats;
	bool parsed_any_page = false;

	for (size_t pi = 0; pi < page_paths.size(); ++pi)
	{
		const std::string& page_path = page_paths[pi];
		std::string page_xml;
		bool p_enc = false;
		if (!impl->readNormalizedXml(zipfile, page_path, page_xml, p_enc))
		{
			if (p_enc)
			{
				impl->m_encrypted = true;
				impl->m_error = true;
				zipfile.close();
				return "";
			}
			continue;
		}

		XmlDocGuard page_doc(parseXmlBuffer(page_xml, mode, impl->m_manage_xml_parser));
		xmlNodePtr page_root = page_doc.doc ? xmlDocGetRootElement(page_doc.doc) : NULL;
		if (!page_root)
			continue;
		parsed_any_page = true;

		std::vector<XpsTextFragment> frags;
		size_t seq = 0;
		bool had_image_brush = false;
		std::string page_dir = dirOfZipPath(page_path);
		impl->traverseFixedPageNode(page_root, zipfile, page_dir, formatting, Matrix2D(),
		                            frags, impl->m_links, seen_images, had_image_brush, seq, p_enc, 0);
		if (!had_image_brush)
			impl->ocrPageRelsFallbackImages(zipfile, page_path, formatting, seen_images, frags, seq, p_enc);

		if (p_enc)
		{
			impl->m_encrypted = true;
			impl->m_error = true;
			zipfile.close();
			return "";
		}

		reconstructOmittedSpacesInFragments(frags, doc_glyph_stats);
		std::string page_text = formatXpsLayoutLines(frags, formatting);
		if (!page_text.empty())
		{
			if (!total_text.empty())
				total_text += '\n';
			total_text += page_text;
		}
	}

	zipfile.close();
	if (!parsed_any_page)
	{
		impl->m_error = true;
		return "";
	}
	return total_text;
}

Metadata XPSParser::metaData()
{
	Metadata meta;
	impl->m_error = false;
	impl->m_encrypted = false;

	DocToTextUnzip zipfile;
	if (!openZip(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
	{
		impl->m_error = true;
		return meta;
	}

	bool enc = false;
	std::string fdseq_target;
	std::string core_target;
	impl->parseRootRelationships(zipfile, fdseq_target, core_target, enc);
	if (core_target.empty())
		core_target = "docProps/core.xml";

	std::string core_xml;
	if (impl->readNormalizedXml(zipfile, core_target, core_xml, enc))
	{
		XmlDocGuard cdoc(parseXmlBuffer(core_xml, PARSE_XML, impl->m_manage_xml_parser));
		xmlNodePtr croot = cdoc.doc ? xmlDocGetRootElement(cdoc.doc) : NULL;
		for (xmlNodePtr ch = croot ? croot->children : NULL; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			std::string val = trimAscii(xmlNodeText(ch));
			if (val.empty())
				continue;
			if (lname == "creator")
			{
				meta.setAuthorType(Metadata::EXTRACTED);
				meta.setAuthor(val);
			}
			else if (lname == "lastModifiedBy")
			{
				meta.setLastModifiedByType(Metadata::EXTRACTED);
				meta.setLastModifiedBy(val);
			}
			else if (lname == "created")
			{
				tm d;
				if (parseFlexibleIsoDate(val, d))
				{
					meta.setCreationDateType(Metadata::EXTRACTED);
					meta.setCreationDate(d);
				}
			}
			else if (lname == "modified")
			{
				tm d;
				if (parseFlexibleIsoDate(val, d))
				{
					meta.setLastModificationDateType(Metadata::EXTRACTED);
					meta.setLastModificationDate(d);
				}
			}
			else if (lname == "title" || lname == "subject" || lname == "description" ||
			         lname == "keywords" || lname == "category")
			{
				meta.addField(lname, Variant(val));
			}
		}
	}

	std::string fdseq_path = impl->resolveFdseqPath(zipfile, enc);
	std::vector<std::string> docs = impl->collectDocumentPaths(zipfile, fdseq_path, PARSE_XML, enc);
	std::vector<std::string> pages = impl->collectPagePaths(zipfile, docs, PARSE_XML, enc);
	if (!pages.empty())
	{
		meta.setPageCountType(Metadata::EXTRACTED);
		meta.setPageCount(static_cast<int>(pages.size()));
	}

	if (enc)
		impl->m_encrypted = true;
	zipfile.close();
	return meta;
}

bool XPSParser::error()
{
	return impl->m_error;
}

bool XPSParser::encrypted()
{
	return impl->m_encrypted;
}
