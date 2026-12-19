#include "officexml_parser.h"

#include "xml_dom_utils.h"
#include "embedded_object_extractor.h"
#include "metadata.h"
#include "misc.h"
#include "odf_ooxml_parser.h"
#include "thread_safe_ole_storage.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <stdint.h>
#include <zlib.h>

using namespace doctotext;
using namespace doctotext::xml_dom_utils;

namespace
{
	static const size_t kMaxOfficeXmlBytes = static_cast<size_t>(64) * 1024u * 1024u;
	static const size_t kMaxProbeBytes = static_cast<size_t>(16) * 1024u;
	static const size_t kMaxBinaryPartBytes = static_cast<size_t>(16) * 1024u * 1024u;
	static const size_t kMaxFlatOpcZipBytes = static_cast<size_t>(128) * 1024u * 1024u;
	static const size_t kMaxZipParts = 4096u;

	enum OfficeXmlKind : uint8_t
	{
		OFFICE_XML_NONE = 0,
		OFFICE_XML_WORD2003 = 1,
		OFFICE_XML_EXCEL2003 = 2,
		OFFICE_XML_FLAT_OPC = 3
	};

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

	std::string normalizeOfficeXmlEncoding(const std::string& raw)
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
					appendUtf8Cp(cp, utf8);
				}
				return utf8;
			}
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

	OfficeXmlKind detectOfficeXmlKind(const std::string& raw_prefix)
	{
		std::string text = normalizeOfficeXmlEncoding(raw_prefix);
		std::string trimmed = trimAscii(text);
		if (trimmed.empty() || trimmed[0] != '<')
			return OFFICE_XML_NONE;
		std::string lower = toLowerAscii(trimmed);
		if (lower.find("http://schemas.microsoft.com/office/2006/xmlpackage") != std::string::npos ||
		    lower.find("<pkg:package") != std::string::npos)
		{
			return OFFICE_XML_FLAT_OPC;
		}
		if (lower.find("http://schemas.microsoft.com/office/word/2003/wordml") != std::string::npos ||
		    lower.find("<w:worddocument") != std::string::npos)
		{
			return OFFICE_XML_WORD2003;
		}
		if (lower.find("urn:schemas-microsoft-com:office:spreadsheet") != std::string::npos)
		{
			return OFFICE_XML_EXCEL2003;
		}
		return OFFICE_XML_NONE;
	}

	bool hasRasterImageMagic(const unsigned char* d, size_t n)
	{
		if (!d || n < 4)
			return false;
		if (n >= 8 && d[0] == 0x89 && d[1] == 0x50 && d[2] == 0x4E && d[3] == 0x47 &&
		    d[4] == 0x0D && d[5] == 0x0A && d[6] == 0x1A && d[7] == 0x0A)
			return true; // PNG
		if (d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF)
			return true; // JPEG
		if (d[0] == 0x42 && d[1] == 0x4D && n >= 14)
			return true; // BMP
		if (n >= 6 && (std::memcmp(d, "GIF87a", 6) == 0 || std::memcmp(d, "GIF89a", 6) == 0))
			return true; // GIF
		if ((d[0] == 'I' && d[1] == 'I' && d[2] == 0x2A && d[3] == 0x00) ||
		    (d[0] == 'M' && d[1] == 'M' && d[2] == 0x00 && d[3] == 0x2A))
			return true; // TIFF
		if (n >= 12 && std::memcmp(d, "RIFF", 4) == 0 && std::memcmp(d + 8, "WEBP", 4) == 0)
			return true; // WEBP
		if (n >= 12 && std::memcmp(d, "\x00\x00\x00\x0CjP  ", 8) == 0)
			return true; // JP2
		if (n >= 4 && d[0] == 0xFF && d[1] == 0x4F && d[2] == 0xFF && d[3] == 0x51)
			return true; // J2K codestream
		return false;
	}

	bool hasOle2Magic(const unsigned char* d, size_t n)
	{
		return d && n >= 8 && std::memcmp(d, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0;
	}

	bool isSupportedRasterExtension(const std::string& name)
	{
		return endsWithIgnoreCase(name, ".png") ||
		       endsWithIgnoreCase(name, ".jpg") ||
		       endsWithIgnoreCase(name, ".jpeg") ||
		       endsWithIgnoreCase(name, ".bmp") ||
		       endsWithIgnoreCase(name, ".dib") ||
		       endsWithIgnoreCase(name, ".gif") ||
		       endsWithIgnoreCase(name, ".tif") ||
		       endsWithIgnoreCase(name, ".tiff") ||
		       endsWithIgnoreCase(name, ".webp") ||
		       endsWithIgnoreCase(name, ".jfif") ||
		       endsWithIgnoreCase(name, ".jp2") ||
		       endsWithIgnoreCase(name, ".j2k") ||
		       endsWithIgnoreCase(name, ".jpx") ||
		       endsWithIgnoreCase(name, ".fit") ||
		       endsWithIgnoreCase(name, ".fits") ||
		       endsWithIgnoreCase(name, ".pix");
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

	void pushU16LE(std::string& dst, uint16_t v)
	{
		dst.push_back(static_cast<char>(v & 0xFFu));
		dst.push_back(static_cast<char>((v >> 8u) & 0xFFu));
	}

	void pushU32LE(std::string& dst, uint32_t v)
	{
		dst.push_back(static_cast<char>(v & 0xFFu));
		dst.push_back(static_cast<char>((v >> 8u) & 0xFFu));
		dst.push_back(static_cast<char>((v >> 16u) & 0xFFu));
		dst.push_back(static_cast<char>((v >> 24u) & 0xFFu));
	}

	bool hasParentTraversalSegment(const std::string& path)
	{
		size_t pos = 0;
		while (pos <= path.size())
		{
			size_t slash = path.find('/', pos);
			std::string seg = (slash == std::string::npos) ? path.substr(pos) : path.substr(pos, slash - pos);
			if (seg == "..")
				return true;
			if (slash == std::string::npos)
				break;
			pos = slash + 1;
		}
		return false;
	}

	std::string buildStoredZipFromParts(const std::vector<std::pair<std::string, std::string> >& entries)
	{
		std::string out;
		std::string cd;
		for (size_t i = 0; i < entries.size(); ++i)
		{
			const std::string& name = entries[i].first;
			const std::string& data = entries[i].second;
			if (name.size() > 65535u || data.size() > kMaxBinaryPartBytes)
				continue;
			const size_t entry_overhead = 30u + 46u + name.size() * 2u;
			if (data.size() > kMaxFlatOpcZipBytes ||
			    out.size() + cd.size() + entry_overhead > kMaxFlatOpcZipBytes - data.size())
				return "";
			uint32_t offset = static_cast<uint32_t>(out.size());
			uLong crc_val = crc32(0L, Z_NULL, 0);
			if (!data.empty())
				crc_val = crc32(crc_val, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size()));
			uint32_t crc = static_cast<uint32_t>(crc_val);
			uint16_t nlen = static_cast<uint16_t>(name.size());
			uint32_t dlen = static_cast<uint32_t>(data.size());

			// Local file header
			pushU32LE(out, 0x04034B50u);
			pushU16LE(out, 20u);
			pushU16LE(out, 0x0800u); // UTF-8 filename flag
			pushU16LE(out, 0u);      // STORE
			pushU16LE(out, 0u);
			pushU16LE(out, 0u);
			pushU32LE(out, crc);
			pushU32LE(out, dlen);
			pushU32LE(out, dlen);
			pushU16LE(out, nlen);
			pushU16LE(out, 0u);
			out += name;
			out += data;

			// Central directory header
			pushU32LE(cd, 0x02014B50u);
			pushU16LE(cd, 20u);
			pushU16LE(cd, 20u);
			pushU16LE(cd, 0x0800u);
			pushU16LE(cd, 0u);
			pushU16LE(cd, 0u);
			pushU16LE(cd, 0u);
			pushU32LE(cd, crc);
			pushU32LE(cd, dlen);
			pushU32LE(cd, dlen);
			pushU16LE(cd, nlen);
			pushU16LE(cd, 0u);
			pushU16LE(cd, 0u);
			pushU16LE(cd, 0u);
			pushU16LE(cd, 0u);
			pushU32LE(cd, 0u);
			pushU32LE(cd, offset);
			cd += name;
		}
		uint32_t cd_off = static_cast<uint32_t>(out.size());
		uint32_t cd_sz = static_cast<uint32_t>(cd.size());
		uint16_t cnt = static_cast<uint16_t>(std::min<size_t>(entries.size(), 65535u));
		out += cd;
		// EOCD
		pushU32LE(out, 0x06054B50u);
		pushU16LE(out, 0u);
		pushU16LE(out, 0u);
		pushU16LE(out, cnt);
		pushU16LE(out, cnt);
		pushU32LE(out, cd_sz);
		pushU32LE(out, cd_off);
		pushU16LE(out, 0u);
		return out;
	}

	std::string escapeXmlAttrValue(const std::string& s)
	{
		std::string out;
		out.reserve(s.size());
		for (size_t i = 0; i < s.size(); ++i)
		{
			char ch = s[i];
			if (ch == '&') out += "&amp;";
			else if (ch == '"') out += "&quot;";
			else if (ch == '<') out += "&lt;";
			else if (ch == '>') out += "&gt;";
			else out.push_back(ch);
		}
		return out;
	}

	std::string serializeXmlSubtreeElement(xmlNodePtr elem)
	{
		if (!elem)
			return "";
		XmlDocGuard tmp_doc(xmlNewDoc(BAD_CAST "1.0"));
		if (!tmp_doc.doc)
			return "";
		xmlNodePtr copied = xmlDocCopyNode(elem, tmp_doc.doc, 1);
		if (!copied)
			return "";
		xmlDocSetRootElement(tmp_doc.doc, copied);
		xmlReconciliateNs(tmp_doc.doc, copied);
		xmlChar* mem = NULL;
		int len = 0;
		xmlDocDumpMemoryEnc(tmp_doc.doc, &mem, &len, "UTF-8");
		std::string res;
		if (mem && len > 0)
			res.assign(reinterpret_cast<const char*>(mem), static_cast<size_t>(len));
		if (mem)
			xmlFree(mem);
		return res;
	}

	std::string extractHyperlinkFromInstrText(const std::string& instr)
	{
		size_t pos = instr.find("HYPERLINK");
		if (pos == std::string::npos)
			return "";
		size_t q1 = instr.find('"', pos + 9);
		if (q1 == std::string::npos)
			return "";
		size_t q2 = instr.find('"', q1 + 1);
		if (q2 == std::string::npos || q2 <= q1 + 1)
			return "";
		return trimAscii(instr.substr(q1 + 1, q2 - q1 - 1));
	}

	void parseOfficeDocumentProperties(xmlNodePtr root, Metadata& meta)
	{
		if (!root)
			return;
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname != "DocumentProperties")
				continue;
			for (xmlNodePtr prop = ch->children; prop != NULL; prop = prop->next)
			{
				if (prop->type != XML_ELEMENT_NODE)
					continue;
				std::string pname = xmlLocalName(prop);
				std::string val = trimAscii(xmlNodeText(prop));
				if (val.empty())
					continue;
				if (pname == "Author")
				{
					meta.setAuthorType(Metadata::EXTRACTED);
					meta.setAuthor(val);
				}
				else if (pname == "LastAuthor")
				{
					meta.setLastModifiedByType(Metadata::EXTRACTED);
					meta.setLastModifiedBy(val);
				}
				else if (pname == "Created")
				{
					tm d;
					if (parseFlexibleIsoDate(val, d))
					{
						meta.setCreationDateType(Metadata::EXTRACTED);
						meta.setCreationDate(d);
					}
				}
				else if (pname == "LastSaved")
				{
					tm d;
					if (parseFlexibleIsoDate(val, d))
					{
						meta.setLastModificationDateType(Metadata::EXTRACTED);
						meta.setLastModificationDate(d);
					}
				}
				else if (pname == "Pages")
				{
					int pc = parsePositiveIntOr(val, 0);
					if (pc > 0)
					{
						meta.setPageCountType(Metadata::EXTRACTED);
						meta.setPageCount(pc);
					}
				}
				else if (pname == "Words")
				{
					int wc = parsePositiveIntOr(val, -1);
					if (wc >= 0)
					{
						meta.setWordCountType(Metadata::EXTRACTED);
						meta.setWordCount(wc);
					}
				}
				else if (pname == "Title" || pname == "Subject" || pname == "Keywords" ||
				         pname == "Description" || pname == "Company" || pname == "Category")
				{
					meta.addField(toLowerAscii(pname), Variant(val));
				}
			}
		}
	}

	std::string formatRowsAsTable(const std::vector<std::vector<std::string> >& rows,
	                              const FormattingStyle& formatting)
	{
		if (rows.empty())
			return "";
		std::string out;
		if (formatting.table_style == TABLE_STYLE_ONE_ROW)
		{
			for (size_t r = 0; r < rows.size(); ++r)
			{
				for (size_t c = 0; c < rows[r].size(); ++c)
				{
					if (!rows[r][c].empty())
					{
						if (!out.empty())
							out += ' ';
						out += rows[r][c];
					}
				}
			}
			if (!out.empty())
				out += '\n';
			return out;
		}
		if (formatting.table_style == TABLE_STYLE_ONE_COL)
		{
			for (size_t r = 0; r < rows.size(); ++r)
			{
				for (size_t c = 0; c < rows[r].size(); ++c)
				{
					if (!rows[r][c].empty())
						appendParagraphBlock(out, rows[r][c]);
				}
			}
			return out;
		}
		for (size_t r = 0; r < rows.size(); ++r)
		{
			std::string line;
			bool any = false;
			for (size_t c = 0; c < rows[r].size(); ++c)
			{
				if (c > 0)
					line += '\t';
				line += rows[r][c];
				if (!rows[r][c].empty())
					any = true;
			}
			if (any)
			{
				out += line;
				out += '\n';
			}
		}
		return out;
	}
} // namespace

struct OfficeXMLParser::Implementation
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

	bool loadNormalizedXml(std::string& out_utf8)
	{
		std::string raw;
		if (m_buffer != NULL)
		{
			if (m_buffer_size == 0 || m_buffer_size > kMaxOfficeXmlBytes)
				return false;
			raw.assign(m_buffer, m_buffer_size);
		}
		else
		{
			std::string prefix;
			if (!readFilePrefix(m_file_name, prefix, kMaxProbeBytes))
				return false;
			if (detectOfficeXmlKind(prefix) == OFFICE_XML_NONE)
				return false;
			if (!readWholeFile(m_file_name, raw) || raw.empty() || raw.size() > kMaxOfficeXmlBytes)
				return false;
		}
		out_utf8 = normalizeOfficeXmlEncoding(raw);
		return !out_utf8.empty();
	}

	bool buildFlatOpcZip(xmlNodePtr root, std::string& out_zip) const
	{
		if (!root)
			return false;
		std::vector<std::pair<std::string, std::string> > parts;
		std::vector<std::pair<std::string, std::string> > overrides;
		std::set<std::string> seen_names;
		bool has_content_types = false;
		bool has_core_props = false;
		bool has_app_props = false;

		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "part")
				continue;
			std::string raw_name = xmlAttrValue(ch, "name");
			std::string ctype = xmlAttrValue(ch, "contentType");
			std::string norm_name = normalizeZipPath(raw_name);
			if (norm_name.empty() || hasParentTraversalSegment(norm_name))
				continue;
			if (!seen_names.insert(toLowerAscii(norm_name)).second)
				continue;

			std::string payload;
			bool got_payload = false;
			for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
			{
				if (sub->type != XML_ELEMENT_NODE)
					continue;
				std::string slname = xmlLocalName(sub);
				if (slname == "xmlData")
				{
					for (xmlNodePtr xe = sub->children; xe != NULL; xe = xe->next)
					{
						if (xe->type == XML_ELEMENT_NODE)
						{
							payload = serializeXmlSubtreeElement(xe);
							got_payload = !payload.empty();
							break;
						}
					}
				}
				else if (slname == "binaryData")
				{
					std::string b64 = xmlNodeText(sub);
					if (b64.size() <= (kMaxBinaryPartBytes / 3u + 2u) * 4u + 65536u)
					{
						std::vector<unsigned char> decoded;
						if (base64Decode(b64, decoded) && decoded.size() <= kMaxBinaryPartBytes)
						{
							if (!decoded.empty())
								payload.assign(reinterpret_cast<const char*>(&decoded[0]), decoded.size());
							got_payload = true;
						}
					}
				}
				if (got_payload)
					break;
			}
			if (!got_payload)
				continue;

			if (asciiEqualsIgnoreCase(norm_name, "[Content_Types].xml"))
				has_content_types = true;
			else if (asciiEqualsIgnoreCase(norm_name, "docProps/core.xml"))
				has_core_props = true;
			else if (asciiEqualsIgnoreCase(norm_name, "docProps/app.xml"))
				has_app_props = true;
			parts.push_back(std::make_pair(norm_name, payload));
			if (!ctype.empty())
				overrides.push_back(std::make_pair("/" + norm_name, ctype));
			if (parts.size() >= kMaxZipParts)
				break;
		}
		if (parts.empty())
			return false;

		if (has_core_props && !has_app_props)
		{
			parts.push_back(std::make_pair(
				std::string("docProps/app.xml"),
				std::string("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
				            "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\"/>")));
			overrides.push_back(std::make_pair(
				std::string("/docProps/app.xml"),
				std::string("application/vnd.openxmlformats-officedocument.extended-properties+xml")));
		}

		if (!has_content_types)
		{
			std::string ct =
				"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
				"<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
				"<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
				"<Default Extension=\"xml\" ContentType=\"application/xml\"/>";
			for (size_t i = 0; i < overrides.size(); ++i)
			{
				ct += "<Override PartName=\"" + escapeXmlAttrValue(overrides[i].first) +
				      "\" ContentType=\"" + escapeXmlAttrValue(overrides[i].second) + "\"/>";
			}
			ct += "</Types>";
			parts.push_back(std::make_pair(std::string("[Content_Types].xml"), ct));
		}

		out_zip = buildStoredZipFromParts(parts);
		return !out_zip.empty();
	}

	EmbeddedExtractionContext* resolveEmbeddedContext(EmbeddedExtractionContext& local_ctx,
	                                                  const FormattingStyle& formatting) const
	{
		EmbeddedExtractionContext* ctx = EmbeddedExtractionContext::current();
		if (ctx)
			return ctx;
		local_ctx.formatting = formatting;
		local_ctx.manage_xml_parser = m_manage_xml_parser;
		local_ctx.verbose_logging = m_verbose_logging;
		local_ctx.log_stream = m_log_stream;
		local_ctx.image_callback = m_image_callback;
		local_ctx.image_user_data = m_image_user_data;
		local_ctx.has_password = m_has_password;
		local_ctx.password = m_password;
		return &local_ctx;
	}

	void processWord2003BinaryBlob(const std::string& name,
	                               const std::string& b64,
	                               const FormattingStyle& formatting,
	                               std::set<std::string>& seen_bins,
	                               std::string& out_ocr,
	                               std::string& out_emb) const
	{
		if (name.empty() || !seen_bins.insert(toLowerAscii(name)).second)
			return;
		if (b64.empty() || b64.size() > (kMaxBinaryPartBytes / 3u + 2u) * 4u + 65536u)
			return;
		std::vector<unsigned char> decoded;
		if (!base64Decode(b64, decoded) || decoded.empty() || decoded.size() > kMaxBinaryPartBytes)
			return;

		// 1. OLE2 container (e.g. oledata.mso or embedded Office document)
		if (hasOle2Magic(&decoded[0], decoded.size()))
		{
			if (!formatting.parse_embedded_files)
				return;
			EmbeddedExtractionContext local_ctx;
			EmbeddedExtractionContext* ctx = resolveEmbeddedContext(local_ctx, formatting);
			std::string nested;
			if (extractFromEmbeddedContainerBuffer(&decoded[0], decoded.size(), name, *ctx, nested) && !nested.empty())
			{
				appendParagraphBlock(out_emb, nested);
				return;
			}
			// Check sub-storages inside OLE2 pool (e.g. Word 2003 oledata.mso)
			ThreadSafeOLEStorage storage(reinterpret_cast<const char*>(&decoded[0]), decoded.size());
			std::vector<std::string> entries;
			if (storage.isValid() && storage.getStreamsAndStoragesList(entries))
			{
				for (size_t i = 0; i < entries.size(); ++i)
				{
					if (storage.enterDirectory(entries[i]))
					{
						std::string sub_txt;
						if (extractFromOLEStorage(storage, name + "/" + entries[i], *ctx, sub_txt) && !sub_txt.empty())
							appendParagraphBlock(out_emb, sub_txt);
						storage.leaveDirectory();
					}
				}
			}
			return;
		}

		// 2. Raster image -> OCR callback
		if (hasRasterImageMagic(&decoded[0], decoded.size()) || isSupportedRasterExtension(name))
		{
			if (!formatting.parse_document_images || !m_image_callback)
				return;
			std::string img_txt = trimAscii(m_image_callback(
				name, reinterpret_cast<const char*>(&decoded[0]), decoded.size(), m_image_user_data));
			if (!img_txt.empty())
				appendParagraphBlock(out_ocr, img_txt);
			return;
		}

		// 3. Other non-metafile embedded payloads (PDF/OOXML/RTF/etc.)
		if (formatting.parse_embedded_files &&
		    !endsWithIgnoreCase(name, ".wmz") && !endsWithIgnoreCase(name, ".emz") &&
		    !endsWithIgnoreCase(name, ".wmf") && !endsWithIgnoreCase(name, ".emf"))
		{
			EmbeddedExtractionContext local_ctx;
			EmbeddedExtractionContext* ctx = resolveEmbeddedContext(local_ctx, formatting);
			std::string nested;
			if (extractFromEmbeddedBuffer(&decoded[0], decoded.size(), name, *ctx, nested) && !nested.empty())
				appendParagraphBlock(out_emb, nested);
		}
	}

	void collectWord2003BinData(xmlNodePtr node,
	                            std::map<std::string, std::pair<std::string, std::string> >& out_bins,
	                            std::vector<std::string>& out_order,
	                            int depth = 0) const
	{
		if (!node || depth > 64)
			return;
		std::string lname = xmlLocalName(node);
		if (lname == "binData")
		{
			std::string name = xmlAttrValue(node, "name");
			if (!name.empty())
			{
				std::string key = toLowerAscii(name);
				if (out_bins.insert(std::make_pair(key, std::make_pair(name, xmlNodeText(node)))).second)
					out_order.push_back(key);
			}
			return;
		}
		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
				collectWord2003BinData(ch, out_bins, out_order, depth + 1);
		}
	}

	void traverseWord2003ParagraphOrInline(
		xmlNodePtr node,
		const FormattingStyle& formatting,
		const std::map<std::string, std::pair<std::string, std::string> >& bin_map,
		std::set<std::string>& seen_bins,
		std::string& para_buf,
		std::string& extra_blocks,
		int depth = 0)
	{
		if (!node || depth > 64)
			return;
		if (node->type == XML_TEXT_NODE || node->type == XML_CDATA_SECTION_NODE)
			return;
		if (node->type != XML_ELEMENT_NODE)
			return;

		std::string lname = xmlLocalName(node);
		if (lname == "del" || lname == "delText" || lname == "pPr" || lname == "rPr" ||
		    lname == "tblPr" || lname == "tblGrid" || lname == "trPr" || lname == "tcPr" ||
		    lname == "binData")
		{
			return;
		}
		if (lname == "instrText")
		{
			std::string url = extractHyperlinkFromInstrText(xmlNodeText(node));
			if (!url.empty())
				m_links.push_back(Link(url, url, 0));
			return;
		}
		if (lname == "t")
		{
			para_buf += xmlNodeText(node);
			return;
		}
		if (lname == "tab")
		{
			para_buf += '\t';
			return;
		}
		if (lname == "br" || lname == "cr")
		{
			para_buf += '\n';
			return;
		}
		if (lname == "hlink")
		{
			std::string dest = trimAscii(xmlAttrValue(node, "dest"));
			size_t before = para_buf.size();
			for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
				traverseWord2003ParagraphOrInline(ch, formatting, bin_map, seen_bins, para_buf, extra_blocks, depth + 1);
			if (!dest.empty())
			{
				std::string ltxt = trimAscii(para_buf.substr(before));
				m_links.push_back(Link(dest, ltxt.empty() ? dest : ltxt, 0));
			}
			return;
		}
		if (lname == "imagedata")
		{
			std::string src = xmlAttrValue(node, "src");
			if (!src.empty())
			{
				std::map<std::string, std::pair<std::string, std::string> >::const_iterator it =
					bin_map.find(toLowerAscii(src));
				if (it != bin_map.end())
				{
					std::string ocr, emb;
					processWord2003BinaryBlob(it->second.first, it->second.second, formatting, seen_bins, ocr, emb);
					if (!ocr.empty())
						appendParagraphBlock(extra_blocks, ocr);
					if (!emb.empty())
						appendParagraphBlock(extra_blocks, emb);
				}
			}
			return;
		}
		if (lname == "txbxContent" || lname == "footnote" || lname == "endnote" ||
		    lname == "comment" || lname == "hdr" || lname == "ftr")
		{
			std::string nested = extractWord2003Container(node, formatting, bin_map, seen_bins, depth + 1);
			if (!nested.empty())
				appendParagraphBlock(extra_blocks, nested);
			return;
		}

		for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
			traverseWord2003ParagraphOrInline(ch, formatting, bin_map, seen_bins, para_buf, extra_blocks, depth + 1);
	}

	std::string extractWord2003Table(
		xmlNodePtr tbl_node,
		const FormattingStyle& formatting,
		const std::map<std::string, std::pair<std::string, std::string> >& bin_map,
		std::set<std::string>& seen_bins,
		int depth)
	{
		std::vector<std::vector<std::string> > rows;
		std::string extra_blocks;
		for (xmlNodePtr tr = tbl_node->children; tr != NULL; tr = tr->next)
		{
			if (tr->type != XML_ELEMENT_NODE || xmlLocalName(tr) != "tr")
				continue;
			std::vector<std::string> row_cells;
			for (xmlNodePtr tc = tr->children; tc != NULL; tc = tc->next)
			{
				if (tc->type != XML_ELEMENT_NODE || xmlLocalName(tc) != "tc")
					continue;
				std::string cell_text = extractWord2003Container(tc, formatting, bin_map, seen_bins, depth + 1);
				// Collapse internal newlines inside single table cell to spaces in TABLE_STYLE_TABLE_LOOK
				if (formatting.table_style != TABLE_STYLE_ONE_COL)
				{
					while (!cell_text.empty() && cell_text[cell_text.size() - 1] == '\n')
						cell_text.erase(cell_text.size() - 1);
					for (size_t k = 0; k < cell_text.size(); ++k)
					{
						if (cell_text[k] == '\n')
							cell_text[k] = ' ';
					}
				}
				row_cells.push_back(cell_text);
			}
			if (!row_cells.empty())
				rows.push_back(row_cells);
		}
		std::string out = formatRowsAsTable(rows, formatting);
		if (!extra_blocks.empty())
			appendParagraphBlock(out, extra_blocks);
		return out;
	}

	std::string extractWord2003Container(
		xmlNodePtr container,
		const FormattingStyle& formatting,
		const std::map<std::string, std::pair<std::string, std::string> >& bin_map,
		std::set<std::string>& seen_bins,
		int depth = 0)
	{
		if (!container || depth > 64)
			return "";
		std::string out;
		for (xmlNodePtr ch = container->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string lname = xmlLocalName(ch);
			if (lname == "p")
			{
				std::string para, extra;
				traverseWord2003ParagraphOrInline(ch, formatting, bin_map, seen_bins, para, extra, depth + 1);
				if (!para.empty())
					appendParagraphBlock(out, para);
				if (!extra.empty())
					appendParagraphBlock(out, extra);
			}
			else if (lname == "tbl")
			{
				std::string tbl = extractWord2003Table(ch, formatting, bin_map, seen_bins, depth + 1);
				if (!tbl.empty())
					appendParagraphBlock(out, tbl);
			}
			else if (lname == "del" || lname == "delText" || lname == "pPr" || lname == "rPr" ||
			         lname == "tblPr" || lname == "tblGrid" || lname == "trPr" || lname == "tcPr" ||
			         lname == "sectPr" || lname == "binData" || lname == "fonts" || lname == "styles" ||
			         lname == "lists" || lname == "docPr")
			{
				if (lname == "sectPr")
				{
					std::string sub = extractWord2003Container(ch, formatting, bin_map, seen_bins, depth + 1);
					if (!sub.empty())
						appendParagraphBlock(out, sub);
				}
			}
			else
			{
				std::string sub = extractWord2003Container(ch, formatting, bin_map, seen_bins, depth + 1);
				if (!sub.empty())
					appendParagraphBlock(out, sub);
			}
		}
		return out;
	}

	std::string extractWord2003Text(xmlNodePtr root, const FormattingStyle& formatting)
	{
		if (!root)
			return "";
		std::map<std::string, std::pair<std::string, std::string> > bin_map;
		std::vector<std::string> bin_order;
		collectWord2003BinData(root, bin_map, bin_order);

		std::set<std::string> seen_bins;
		std::string out;
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			if (xmlLocalName(ch) == "body")
			{
				std::string body = extractWord2003Container(ch, formatting, bin_map, seen_bins, 0);
				if (!body.empty())
					appendParagraphBlock(out, body);
			}
		}

		// Also process any unreferenced <w:binData> (images or OLE containers like oledata.mso)
		for (size_t i = 0; i < bin_order.size(); ++i)
		{
			const std::pair<std::string, std::string>& entry = bin_map[bin_order[i]];
			std::string ocr, emb;
			processWord2003BinaryBlob(entry.first, entry.second, formatting, seen_bins, ocr, emb);
			if (!ocr.empty())
				appendParagraphBlock(out, ocr);
			if (!emb.empty())
				appendParagraphBlock(out, emb);
		}
		return out;
	}

	std::string extractExcel2003Text(xmlNodePtr root, const FormattingStyle& formatting)
	{
		if (!root)
			return "";
		std::string out;
		for (xmlNodePtr ws = root->children; ws != NULL; ws = ws->next)
		{
			if (ws->type != XML_ELEMENT_NODE || xmlLocalName(ws) != "Worksheet")
				continue;
			std::string sheet_name = trimAscii(xmlAttrValue(ws, "Name"));
			std::vector<std::vector<std::string> > rows;
			for (xmlNodePtr ch = ws->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE || xmlLocalName(ch) != "Table")
					continue;
				for (xmlNodePtr rnode = ch->children; rnode != NULL; rnode = rnode->next)
				{
					if (rnode->type != XML_ELEMENT_NODE || xmlLocalName(rnode) != "Row")
						continue;
					std::vector<std::string> cells;
					size_t col_idx = 0;
					for (xmlNodePtr cnode = rnode->children; cnode != NULL; cnode = cnode->next)
					{
						if (cnode->type != XML_ELEMENT_NODE || xmlLocalName(cnode) != "Cell")
							continue;
						std::string idx_str = xmlAttrValue(cnode, "Index");
						if (!idx_str.empty())
						{
							int target_1 = parsePositiveIntOr(idx_str, 0);
							if (target_1 > 0 && static_cast<size_t>(target_1 - 1) > col_idx &&
							    static_cast<size_t>(target_1 - 1) <= 1024u)
							{
								col_idx = static_cast<size_t>(target_1 - 1);
							}
						}
						while (cells.size() <= col_idx)
							cells.push_back("");

						std::string val;
						for (xmlNodePtr dnode = cnode->children; dnode != NULL; dnode = dnode->next)
						{
							if (dnode->type != XML_ELEMENT_NODE)
								continue;
							std::string dname = xmlLocalName(dnode);
							if (dname == "Data" || dname == "Comment")
							{
								std::string part = xmlNodeText(dnode);
								if (!part.empty())
								{
									if (!val.empty())
										val += ' ';
									val += part;
								}
							}
						}
						std::string href = trimAscii(xmlAttrValue(cnode, "HRef"));
						if (!href.empty())
							m_links.push_back(Link(href, val.empty() ? href : val, 0));

						for (size_t k = 0; k < val.size(); ++k)
						{
							if (val[k] == '\r' || val[k] == '\n')
								val[k] = ' ';
						}
						cells[col_idx] = val;
						++col_idx;
					}
					if (!cells.empty())
						rows.push_back(cells);
				}
			}
			std::string table_str = formatRowsAsTable(rows, formatting);
			if (!table_str.empty())
			{
				if (!sheet_name.empty())
					appendParagraphBlock(out, sheet_name);
				appendParagraphBlock(out, table_str);
			}
		}
		return out;
	}
};

OfficeXMLParser::OfficeXMLParser(const std::string& file_name)
{
	impl = new Implementation();
	impl->m_file_name = file_name;
}

OfficeXMLParser::OfficeXMLParser(const char* buffer, size_t size)
{
	impl = new Implementation();
	impl->m_file_name = "Memory buffer";
	impl->m_buffer = buffer;
	impl->m_buffer_size = size;
}

OfficeXMLParser::~OfficeXMLParser()
{
	delete impl;
}

void OfficeXMLParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void OfficeXMLParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void OfficeXMLParser::setManageXmlParser(bool manage)
{
	impl->m_manage_xml_parser = manage;
}

void OfficeXMLParser::setImageParserCallback(ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void OfficeXMLParser::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

bool OfficeXMLParser::isOfficeXML()
{
	impl->m_error = false;
	impl->m_encrypted = false;
	std::string prefix;
	if (impl->m_buffer != NULL)
	{
		if (impl->m_buffer_size == 0)
			return false;
		size_t n = std::min(impl->m_buffer_size, kMaxProbeBytes);
		prefix.assign(impl->m_buffer, n);
	}
	else
	{
		if (!readFilePrefix(impl->m_file_name, prefix, kMaxProbeBytes))
		{
			impl->m_error = true;
			return false;
		}
	}
	return detectOfficeXmlKind(prefix) != OFFICE_XML_NONE;
}

void OfficeXMLParser::getLinks(std::vector<Link>& links)
{
	links = impl->m_links;
}

std::string OfficeXMLParser::plainText(XmlParseMode mode, FormattingStyle& formatting)
{
	impl->m_error = false;
	impl->m_encrypted = false;
	impl->m_links.clear();

	std::string xml_utf8;
	if (!impl->loadNormalizedXml(xml_utf8))
	{
		impl->m_error = true;
		return "";
	}

	OfficeXmlKind kind = detectOfficeXmlKind(xml_utf8.substr(0, std::min(xml_utf8.size(), kMaxProbeBytes)));
	if (kind == OFFICE_XML_NONE)
	{
		impl->m_error = true;
		return "";
	}

	XmlDocGuard doc(parseXmlBuffer(xml_utf8, mode, impl->m_manage_xml_parser));
	xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
	if (!root)
	{
		impl->m_error = true;
		return "";
	}

	if (kind == OFFICE_XML_FLAT_OPC)
	{
		std::string zip_buf;
		if (!impl->buildFlatOpcZip(root, zip_buf))
		{
			impl->m_error = true;
			return "";
		}
		ODFOOXMLParser ooxml(zip_buf.data(), zip_buf.size());
		if (impl->m_verbose_logging)
			ooxml.setVerboseLogging(true);
		if (impl->m_log_stream != &std::cerr)
			ooxml.setLogStream(*impl->m_log_stream);
		if (!impl->m_manage_xml_parser)
			ooxml.setManageXmlParser(false);
		if (impl->m_image_callback && formatting.parse_document_images)
			ooxml.setImageParserCallback(impl->m_image_callback, impl->m_image_user_data);
		if (impl->m_has_password)
			ooxml.setPassword(impl->m_password);
		std::string txt = ooxml.plainText(mode, formatting);
		ooxml.getLinks(impl->m_links);
		if (ooxml.encrypted())
			impl->m_encrypted = true;
		if (ooxml.error())
			impl->m_error = true;
		return txt;
	}

	if (kind == OFFICE_XML_WORD2003)
		return impl->extractWord2003Text(root, formatting);

	return impl->extractExcel2003Text(root, formatting);
}

Metadata OfficeXMLParser::metaData()
{
	Metadata meta;
	impl->m_error = false;
	impl->m_encrypted = false;

	std::string xml_utf8;
	if (!impl->loadNormalizedXml(xml_utf8))
	{
		impl->m_error = true;
		return meta;
	}

	OfficeXmlKind kind = detectOfficeXmlKind(xml_utf8.substr(0, std::min(xml_utf8.size(), kMaxProbeBytes)));
	if (kind == OFFICE_XML_NONE)
	{
		impl->m_error = true;
		return meta;
	}

	XmlDocGuard doc(parseXmlBuffer(xml_utf8, PARSE_XML, impl->m_manage_xml_parser));
	xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
	if (!root)
	{
		impl->m_error = true;
		return meta;
	}

	if (kind == OFFICE_XML_FLAT_OPC)
	{
		std::string zip_buf;
		if (!impl->buildFlatOpcZip(root, zip_buf))
		{
			impl->m_error = true;
			return meta;
		}
		ODFOOXMLParser ooxml(zip_buf.data(), zip_buf.size());
		if (impl->m_verbose_logging)
			ooxml.setVerboseLogging(true);
		if (impl->m_log_stream != &std::cerr)
			ooxml.setLogStream(*impl->m_log_stream);
		if (!impl->m_manage_xml_parser)
			ooxml.setManageXmlParser(false);
		meta = ooxml.metaData();
		if (ooxml.encrypted())
			impl->m_encrypted = true;
		if (ooxml.error())
			impl->m_error = true;
		return meta;
	}

	parseOfficeDocumentProperties(root, meta);
	return meta;
}

bool OfficeXMLParser::error()
{
	return impl->m_error;
}

bool OfficeXMLParser::encrypted()
{
	return impl->m_encrypted;
}
