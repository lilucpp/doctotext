#include "uof_parser.h"

#define ENABLE_SM4_OFB
#define ENABLE_SM4_CFB
extern "C"
{
#include "gmssl/mem.h"
#include "gmssl/sm3.h"
#include "gmssl/sm4.h"
}

#include "xml_dom_utils.h"
#include "embedded_object_extractor.h"
#include "metadata.h"
#include "misc.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <utility>
#include <vector>

using namespace doctotext;
using namespace doctotext::xml_dom_utils;

namespace
{
	bool isHexDigit(unsigned char c)
	{
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
	}

	// Normalizes UOF 1.x ("段落") and UOF 2.0/3.0 ("段落_416B") names to base semantic tag name.
	std::string stripUofSuffix(const std::string& name)
	{
		if (name.size() > 5 && name[name.size() - 5] == '_')
		{
			bool all_hex = true;
			for (size_t i = name.size() - 4; i < name.size(); ++i)
			{
				if (!isHexDigit(static_cast<unsigned char>(name[i])))
				{
					all_hex = false;
					break;
				}
			}
			if (all_hex)
				return name.substr(0, name.size() - 5);
		}
		return name;
	}

	std::string uofBaseName(xmlNodePtr node)
	{
		return stripUofSuffix(xmlLocalName(node));
	}

	std::string uofAttr(xmlNodePtr node, const char* base_name, const char* alt_name = NULL)
	{
		if (!node || !base_name)
			return "";
		for (xmlAttrPtr prop = node->properties; prop != NULL; prop = prop->next)
		{
			if (!prop->name)
				continue;
			std::string raw(reinterpret_cast<const char*>(prop->name));
			std::string stripped = stripUofSuffix(raw);
			if (stripped == base_name || raw == base_name || (alt_name && (stripped == alt_name || raw == alt_name)))
			{
				xmlChar* val = xmlNodeListGetString(node->doc, prop->children, 1);
				if (!val)
					return "";
				std::string res(reinterpret_cast<const char*>(val));
				xmlFree(val);
				return res;
			}
		}
		return "";
	}

	bool hasUofNamespaceText(const std::string& s)
	{
		return s.find("schemas.uof.org/cn/") != std::string::npos ||
		       s.find("www.nits.org.cn/uof3/") != std::string::npos;
	}

	bool isUofNamespaceHref(const std::string& ns)
	{
		return ns.find("schemas.uof.org/cn/") != std::string::npos ||
		       ns.find("www.nits.org.cn/uof3/") != std::string::npos;
	}

	bool isXmlPrefixBuffer(const char* buf, size_t len)
	{
		if (!buf || len == 0)
			return false;
		size_t i = 0;
		if (len >= 3 &&
		    static_cast<unsigned char>(buf[0]) == 0xEF &&
		    static_cast<unsigned char>(buf[1]) == 0xBB &&
		    static_cast<unsigned char>(buf[2]) == 0xBF)
		{
			i = 3;
		}
		while (i < len && std::isspace(static_cast<unsigned char>(buf[i])))
			++i;
		return i < len && buf[i] == '<';
	}

	bool openZipSource(const std::string* file_name,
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

	struct UofObjectPayload
	{
		std::string id;
		std::string data_type;
		std::string data_base64;
		std::string path;
	};

	struct UofHyperlinkDef
	{
		std::string id;
		std::string source;
		std::string target;
		std::string tip;
	};

	struct UofCommentDef
	{
		std::string id;
		std::string author;
		std::string date;
		std::string text;
	};

	struct UofGraphicMap
	{
		std::map<std::string, xmlNodePtr> graphics;
		std::vector<xmlDocPtr> owned_docs;

		~UofGraphicMap()
		{
			for (size_t i = 0; i < owned_docs.size(); ++i)
			{
				if (owned_docs[i])
					xmlFreeDoc(owned_docs[i]);
			}
		}
	};

	struct UofSharedStrings
	{
		std::vector<std::string> by_index;
		std::map<std::string, std::string> by_id;
	};

	static const int kMaxUofXmlDepth = 32;
	static const int kMaxUofCols = 16384;
	static const uint32_t kMaxYozoIterations = 1000000u;
	static const size_t kYozoChunkSize = 4096u;
	static const size_t kMaxUofDecryptedZipBytes = static_cast<size_t>(128) * 1024u * 1024u;

	const uint8_t kYozoSbox[256] = {
		0x9c,0x42,0x50,0xf4,0x91,0xef,0x98,0x7a,0x33,0x54,0x0b,0x43,0xed,0xcf,0xac,0x62,
		0x47,0x07,0xa7,0xfc,0xf3,0x73,0x17,0xba,0x83,0x59,0x3c,0x19,0xe6,0x85,0x4f,0xa8,
		0x68,0x6b,0x81,0xb2,0x71,0x64,0xda,0x8b,0xf8,0xeb,0x0f,0x4b,0x70,0x56,0x9d,0x35,
		0x1e,0x24,0x0e,0x5e,0x63,0x58,0xd1,0xa2,0x25,0x22,0x7c,0x3b,0x01,0x21,0x78,0x87,
		0xea,0xbf,0x8a,0xd2,0x40,0xc7,0x38,0xb5,0xa3,0xf7,0xf2,0xce,0xf9,0x61,0x15,0xa1,
		0xe0,0xae,0x5d,0xa4,0x9b,0x34,0x1a,0x55,0xad,0x93,0x32,0x30,0xf5,0x8c,0xb1,0xe3,
		0x1d,0xf6,0xe2,0x2e,0x82,0x66,0xca,0x60,0xc0,0x29,0x23,0xab,0x0d,0x53,0x4e,0x6f,
		0xd5,0xdb,0x37,0x45,0xde,0xfd,0x8e,0x2f,0x03,0xff,0x6a,0x72,0x6d,0x6c,0x5b,0x51,
		0xd6,0x90,0xe9,0xfe,0xcc,0xe1,0x3d,0xb7,0x16,0xb6,0x14,0xc2,0x28,0xfb,0x2c,0x05,
		0x8d,0x1b,0xaf,0x92,0xbb,0xdd,0xbc,0x7f,0x11,0xd9,0x5c,0x41,0x1f,0x10,0x5a,0xd8,
		0x0a,0xc1,0x31,0x88,0xa5,0xcd,0x7b,0xbd,0x2d,0x74,0xd0,0x12,0xb8,0xe5,0xb4,0xb0,
		0xd4,0x00,0x46,0x57,0x9f,0xd3,0x27,0x52,0x4c,0x36,0x02,0xe7,0xa0,0xc4,0xc8,0x9e,
		0xe4,0xb3,0x1c,0xa9,0xc9,0x08,0xe8,0x95,0x80,0xdf,0x94,0xfa,0x75,0x8f,0x3f,0xa6,
		0x89,0x69,0x97,0x4a,0x0c,0x96,0x77,0x7e,0x65,0xb9,0xf1,0x09,0xc5,0x6e,0xc6,0x84,
		0x18,0xf0,0x7d,0xec,0x3a,0xdc,0x4d,0x20,0x79,0xee,0x5f,0x3e,0xd7,0xcb,0x39,0x48,
		0x2b,0x67,0x9a,0x76,0x2a,0xbe,0x04,0xc3,0xaa,0x44,0x13,0x26,0x49,0x86,0x06,0x99
	};

	const uint8_t kYozoCVerify[8] = {0x25,0xb2,0x31,0x7a,0x0c,0xb9,0xe1,0xf6};
	const uint8_t kYozoCKey[8]    = {0x8b,0xfd,0xfe,0x85,0x30,0x61,0x34,0x4e};
	const uint8_t kYozoCIV[8]     = {0xea,0xa4,0x69,0xe7,0x3b,0x4b,0x3e,0x79};

	inline void yozoSboxLe32(uint32_t n, uint8_t out[4])
	{
		out[0] = kYozoSbox[n & 0xFFu];
		out[1] = kYozoSbox[(n >> 8) & 0xFFu];
		out[2] = kYozoSbox[(n >> 16) & 0xFFu];
		out[3] = kYozoSbox[(n >> 24) & 0xFFu];
	}

	struct ScopedSecretString
	{
		std::string& ref;
		explicit ScopedSecretString(std::string& s) : ref(s) {}
		~ScopedSecretString()
		{
			if (!ref.empty())
				gmssl_secure_clear(&ref[0], ref.size());
		}
		ScopedSecretString(const ScopedSecretString&) = delete;
		ScopedSecretString& operator=(const ScopedSecretString&) = delete;
	};

	struct ScopedSecretVec
	{
		std::vector<uint8_t>& ref;
		explicit ScopedSecretVec(std::vector<uint8_t>& v) : ref(v) {}
		~ScopedSecretVec()
		{
			if (!ref.empty())
				gmssl_secure_clear(&ref[0], ref.size());
		}
		ScopedSecretVec(const ScopedSecretVec&) = delete;
		ScopedSecretVec& operator=(const ScopedSecretVec&) = delete;
	};

	void utf8ToUtf16LeBytes(const std::string& utf8, std::vector<uint8_t>& out)
	{
		out.clear();
		out.reserve(utf8.size() * 2u);
		const size_t n = utf8.size();
		size_t i = 0;
		auto emit16 = [&out](uint16_t u) {
			out.push_back(static_cast<uint8_t>(u & 0xFFu));
			out.push_back(static_cast<uint8_t>((u >> 8) & 0xFFu));
		};
		while (i < n)
		{
			uint8_t b0 = static_cast<uint8_t>(utf8[i]);
			uint32_t cp = 0xFFFDu;
			if (b0 < 0x80u)
			{
				cp = b0;
				++i;
			}
			else if ((b0 & 0xE0u) == 0xC0u && i + 1 < n)
			{
				uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				if ((b1 & 0xC0u) == 0x80u && b0 >= 0xC2u)
				{
					cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
					i += 2;
				}
				else
					++i;
			}
			else if ((b0 & 0xF0u) == 0xE0u && i + 2 < n)
			{
				uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				uint8_t b2 = static_cast<uint8_t>(utf8[i + 2]);
				if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u)
				{
					uint32_t cand = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
					if (cand >= 0x0800u && !(cand >= 0xD800u && cand <= 0xDFFFu))
					{
						cp = cand;
						i += 3;
					}
					else
						++i;
				}
				else
					++i;
			}
			else if ((b0 & 0xF8u) == 0xF0u && i + 3 < n)
			{
				uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				uint8_t b2 = static_cast<uint8_t>(utf8[i + 2]);
				uint8_t b3 = static_cast<uint8_t>(utf8[i + 3]);
				if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u)
				{
					uint32_t cand = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) | ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
					if (cand >= 0x10000u && cand <= 0x10FFFFu)
					{
						cp = cand;
						i += 4;
					}
					else
						++i;
				}
				else
					++i;
			}
			else
			{
				++i;
			}
			if (cp <= 0xFFFFu)
			{
				emit16(static_cast<uint16_t>(cp));
			}
			else
			{
				cp -= 0x10000u;
				emit16(static_cast<uint16_t>(0xD800u + (cp >> 10)));
				emit16(static_cast<uint16_t>(0xDC00u + (cp & 0x3FFu)));
			}
		}
	}

	struct YozoEncryptionParams
	{
		std::vector<unsigned char> cipher_value;
		std::vector<unsigned char> enc_salt;
		std::vector<unsigned char> pwd_salt;
		std::vector<unsigned char> digest_value;
		uint32_t iterations;
		YozoEncryptionParams() : iterations(0) {}
	};

	std::string toAsciiLowerStr(const std::string& s)
	{
		std::string out = s;
		for (size_t i = 0; i < out.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(out[i]);
			if (c >= 'A' && c <= 'Z')
				out[i] = static_cast<char>(c - 'A' + 'a');
		}
		return out;
	}

	int parseBoundedInt(const std::string& raw, int min_val, int max_val, int fallback)
	{
		if (raw.empty())
			return fallback;
		char* endp = NULL;
		long v = std::strtol(raw.c_str(), &endp, 10);
		if (endp == raw.c_str() || v < static_cast<long>(min_val) || v > static_cast<long>(max_val))
			return fallback;
		return static_cast<int>(v);
	}

	int parseSheetNumberSuffix(const std::string& path)
	{
		// Extract sheet%d from worksheets/sheet12/content.xml
		std::string lower = toAsciiLowerStr(path);
		size_t p = lower.find("sheet");
		if (p == std::string::npos)
			return 0;
		p += 5;
		return parseBoundedInt(lower.substr(p), 0, 100000, 0);
	}

	bool isImageExtOrType(const std::string& s)
	{
		std::string lower = s;
		std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
		return lower.find("png") != std::string::npos ||
		       lower.find("jpg") != std::string::npos ||
		       lower.find("jpeg") != std::string::npos ||
		       lower.find("bmp") != std::string::npos ||
		       lower.find("gif") != std::string::npos ||
		       lower.find("tif") != std::string::npos ||
		       lower.find("webp") != std::string::npos;
	}
} // namespace

struct UOFParser::Implementation
{
	const char* m_buffer;
	size_t m_buffer_size;
	std::string m_file_name;
	bool m_verbose_logging;
	std::ostream* m_log_stream;
	bool m_manage_xml_parser;
	ImageParserCallback m_image_callback;
	void* m_image_user_data;
	bool m_has_password;
	std::string m_password;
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

	bool sourceHasZipMagic() const
	{
		if (m_buffer != NULL && m_buffer_size >= 4)
			return hasZipMagic(reinterpret_cast<const unsigned char*>(m_buffer), m_buffer_size);
		std::string hdr;
		if (readFilePrefix(m_file_name, hdr, 16) && hdr.size() >= 4)
			return hasZipMagic(reinterpret_cast<const unsigned char*>(hdr.data()), hdr.size());
		return false;
	}

	bool loadFlatXmlSource(std::string& out_xml) const
	{
		if (m_buffer != NULL && m_buffer_size > 0)
		{
			out_xml.assign(m_buffer, m_buffer_size);
			return true;
		}
		return readWholeFile(m_file_name, out_xml);
	}

	std::string formatUofComment(const std::string& author, const std::string& date, const std::string& body)
	{
		std::string s = "\n[[[COMMENT BY " + author + " (" + date + ")]]]\n" + body;
		if (body.empty() || body[body.size() - 1] != '\n')
			s += '\n';
		s += "[[[---]]]\n";
		return s;
	}

	void collectGraphicsFromSubtree(xmlNodePtr root, UofGraphicMap& gmap, int depth = 0)
	{
		if (!root || depth > kMaxUofXmlDepth)
			return;
		std::string bn = uofBaseName(root);
		if (bn == "图形")
		{
			std::string id = uofAttr(root, "标识符");
			if (!id.empty())
				gmap.graphics[id] = root;
		}
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
				collectGraphicsFromSubtree(ch, gmap, depth + 1);
		}
	}

	std::string resolveAnchorGraphicRef(xmlNodePtr anchor_node)
	{
		if (!anchor_node)
			return "";
		std::string gref = uofAttr(anchor_node, "图形引用");
		if (!gref.empty())
			return gref;
		// UOF 1.x stores <字:图形 字:图形引用="..."/> as a child element of <字:锚点>.
		for (xmlNodePtr ch = anchor_node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE || uofBaseName(ch) != "图形")
				continue;
			gref = uofAttr(ch, "图形引用");
			if (gref.empty())
				gref = uofAttr(ch, "标识符");
			if (!gref.empty())
				return gref;
		}
		return "";
	}

	void collectObjects(xmlNodePtr root, std::map<std::string, UofObjectPayload>& obj_map, int depth = 0)
	{
		if (!root || depth > kMaxUofXmlDepth)
			return;
		std::string bn = uofBaseName(root);
		if (bn == "其他对象" || bn == "对象数据")
		{
			UofObjectPayload p;
			p.id = uofAttr(root, "标识符");
			p.data_type = uofAttr(root, "公共类型");
			if (p.data_type.empty())
				p.data_type = uofAttr(root, "私有类型");
			if (p.data_type.empty())
				p.data_type = uofAttr(root, "类型");
			p.path = uofAttr(root, "路径");
			for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string cbn = uofBaseName(ch);
				if (cbn == "数据")
					p.data_base64 = xmlNodeText(ch);
				else if (cbn == "路径" && p.path.empty())
					p.path = trimAscii(xmlNodeText(ch));
			}
			if (!p.id.empty())
				obj_map[p.id] = p;
		}
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
				collectObjects(ch, obj_map, depth + 1);
		}
	}

	void collectHyperlinks(xmlNodePtr root, std::vector<UofHyperlinkDef>& out_links, std::map<std::string, UofHyperlinkDef>& by_source, int depth = 0)
	{
		if (!root || depth > kMaxUofXmlDepth)
			return;
		if (uofBaseName(root) == "超级链接")
		{
			UofHyperlinkDef def;
			def.id = uofAttr(root, "标识符");
			for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string cbn = uofBaseName(ch);
				if (cbn == "链源")
					def.source = trimAscii(xmlNodeText(ch));
				else if (cbn == "目标")
					def.target = trimAscii(xmlNodeText(ch));
				else if (cbn == "提示")
					def.tip = trimAscii(xmlNodeText(ch));
			}
			if (!def.target.empty())
			{
				out_links.push_back(def);
				if (!def.source.empty())
					by_source[def.source] = def;
			}
			return;
		}
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
				collectHyperlinks(ch, out_links, by_source, depth + 1);
		}
	}

	void collectComments(xmlNodePtr root,
	                     const UofGraphicMap& gmap,
	                     DocToTextUnzip* zipfile,
	                     const std::map<std::string, UofObjectPayload>& obj_map,
	                     XmlParseMode mode,
	                     const FormattingStyle& formatting,
	                     std::vector<UofCommentDef>& out_comments,
	                     std::map<std::string, UofCommentDef>& by_id,
	                     std::set<std::string>& seen_images,
	                     bool& out_encrypted,
	                     int depth = 0)
	{
		if (!root || depth > kMaxUofXmlDepth)
			return;
		std::string bn = uofBaseName(root);
		if (bn == "批注")
		{
			UofCommentDef c;
			c.id = uofAttr(root, "标识符");
			if (c.id.empty())
				c.id = uofAttr(root, "区域引用");
			c.author = uofAttr(root, "作者");
			c.date = uofAttr(root, "日期");
			std::set<std::string> dummy_rendered;
			for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string cbn = uofBaseName(ch);
				if (cbn == "段落" || cbn == "文字表" || cbn == "文本内容")
				{
					extractWordNode(ch, gmap, zipfile, obj_map, mode, formatting, c.text, dummy_rendered, seen_images, out_encrypted, 0);
				}
				else if (cbn == "文本")
				{
					for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
					{
						if (sub->type == XML_ELEMENT_NODE && uofBaseName(sub) == "文本内容")
						{
							std::string t = trimAscii(xmlNodeText(sub));
							if (!t.empty())
								appendParagraphBlock(c.text, t);
						}
					}
				}
			}
			c.text = trimAscii(c.text);
			if (!c.text.empty())
			{
				out_comments.push_back(c);
				if (!c.id.empty())
					by_id[c.id] = c;
			}
			return;
		}
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
				collectComments(ch, gmap, zipfile, obj_map, mode, formatting, out_comments, by_id, seen_images, out_encrypted, depth + 1);
		}
	}

	void dispatchImageFromZipOrObject(const std::string& media_hint,
	                                  const std::string& obj_ref,
	                                  DocToTextUnzip* zipfile,
	                                  const std::map<std::string, UofObjectPayload>& obj_map,
	                                  const FormattingStyle& formatting,
	                                  std::string& out_text,
	                                  std::set<std::string>& seen_images,
	                                  bool& out_encrypted)
	{
		if (!m_image_callback || !formatting.parse_document_images)
			return;

		std::string resolved_path = media_hint;
		const size_t max_b64_len = (kMaxDocumentImageBytes / 3u + 2u) * 4u + 65536u;

		if (!obj_ref.empty())
		{
			if (seen_images.count("embobj:" + obj_ref))
				return;
			std::map<std::string, UofObjectPayload>::const_iterator it = obj_map.find(obj_ref);
			if (it != obj_map.end())
			{
				if (resolved_path.empty())
					resolved_path = it->second.path;
				if (!it->second.data_base64.empty() && isImageExtOrType(it->second.data_type + resolved_path))
				{
					std::string key = "obj:" + obj_ref;
					if (!seen_images.insert(key).second)
						return;
					if (it->second.data_base64.size() > max_b64_len)
						return;
					std::vector<unsigned char> raw;
					if (base64Decode(it->second.data_base64, raw) && !raw.empty() && raw.size() <= kMaxDocumentImageBytes)
					{
						std::string label = resolved_path.empty() ? obj_ref : resolved_path;
						std::string ocr = trimAscii(m_image_callback(
							label, reinterpret_cast<const char*>(&raw[0]), raw.size(), m_image_user_data));
						if (!ocr.empty())
							appendParagraphBlock(out_text, ocr);
					}
					return;
				}
			}
		}

		if (zipfile && !resolved_path.empty())
		{
			std::string zip_rel = resolveZipPath("", resolved_path);
			if (!zip_rel.empty() && isImageExtOrType(zip_rel) && seen_images.insert("zip:" + zip_rel).second)
			{
				std::string img_bytes;
				bool enc = false;
				if (readZipEntryBounded(*zipfile, zip_rel, m_has_password, m_password, kMaxDocumentImageBytes, img_bytes, enc) && !img_bytes.empty())
				{
					std::string ocr = trimAscii(m_image_callback(zip_rel, img_bytes.data(), img_bytes.size(), m_image_user_data));
					if (!ocr.empty())
						appendParagraphBlock(out_text, ocr);
				}
				else if (enc)
				{
					out_encrypted = true;
				}
			}
		}
	}

	void dispatchEmbeddedObjectByRef(const std::string& obj_ref,
	                                 DocToTextUnzip* zipfile,
	                                 const std::map<std::string, UofObjectPayload>& obj_map,
	                                 XmlParseMode mode,
	                                 const FormattingStyle& formatting,
	                                 std::string& out_text,
	                                 std::set<std::string>& seen_objects,
	                                 bool& out_encrypted)
	{
		if (!formatting.parse_embedded_files || obj_ref.empty())
			return;
		if (seen_objects.count("obj:" + obj_ref) || !seen_objects.insert("embobj:" + obj_ref).second)
			return;
		std::map<std::string, UofObjectPayload>::const_iterator it = obj_map.find(obj_ref);
		if (it == obj_map.end())
			return;

		EmbeddedExtractionContext local_ctx;
		EmbeddedExtractionContext* ctx = EmbeddedExtractionContext::current();
		if (ctx == NULL)
		{
			local_ctx.formatting = formatting;
			local_ctx.xml_parse_mode = mode;
			local_ctx.manage_xml_parser = m_manage_xml_parser;
			local_ctx.verbose_logging = m_verbose_logging;
			local_ctx.log_stream = m_log_stream;
			local_ctx.image_callback = m_image_callback;
			local_ctx.image_user_data = m_image_user_data;
			local_ctx.has_password = m_has_password;
			local_ctx.password = m_password;
			ctx = &local_ctx;
		}

		std::string bytes;
		std::string hint = it->second.path;
		if (!it->second.data_base64.empty())
		{
			const size_t max_b64_len = (ctx->max_bytes / 3u + 2u) * 4u + 65536u;
			if (it->second.data_base64.size() <= max_b64_len)
			{
				std::vector<unsigned char> raw;
				if (base64Decode(it->second.data_base64, raw) && !raw.empty() && raw.size() <= ctx->max_bytes)
					bytes.assign(reinterpret_cast<const char*>(&raw[0]), raw.size());
			}
		}
		else if (zipfile && !hint.empty())
		{
			std::string zip_rel = resolveZipPath("", hint);
			if (!zip_rel.empty() && seen_objects.insert("emb:" + zip_rel).second)
			{
				bool enc = false;
				if (!readZipEntryBounded(*zipfile, zip_rel, m_has_password, m_password, ctx->max_bytes, bytes, enc) && enc)
					out_encrypted = true;
			}
		}
		if (bytes.empty())
			return;

		std::string nested;
		if (extractFromEmbeddedContainerBuffer(
			reinterpret_cast<const unsigned char*>(bytes.data()),
			bytes.size(),
			hint.empty() ? obj_ref : hint,
			*ctx,
			nested) && !nested.empty())
		{
			appendParagraphBlock(out_text, nested);
		}
	}

	void dispatchRemainingObjects(DocToTextUnzip* zipfile,
	                              const std::map<std::string, UofObjectPayload>& obj_map,
	                              XmlParseMode mode,
	                              const FormattingStyle& formatting,
	                              std::string& out_text,
	                              std::set<std::string>& seen_images,
	                              bool& out_encrypted)
	{
		for (std::map<std::string, UofObjectPayload>::const_iterator it = obj_map.begin(); it != obj_map.end(); ++it)
		{
			if (m_image_callback && formatting.parse_document_images)
				dispatchImageFromZipOrObject("", it->first, zipfile, obj_map, formatting, out_text, seen_images, out_encrypted);
			if (formatting.parse_embedded_files)
			{
				std::string lt = toAsciiLowerStr(it->second.data_type);
				if (lt == "eof" || lt == "ole" || lt == "ole2" || lt == "package")
					dispatchEmbeddedObjectByRef(it->first, zipfile, obj_map, mode, formatting, out_text, seen_images, out_encrypted);
			}
		}
	}

	void extractGraphicNode(xmlNodePtr graphic_node,
	                        const UofGraphicMap& gmap,
	                        DocToTextUnzip* zipfile,
	                        const std::map<std::string, UofObjectPayload>& obj_map,
	                        XmlParseMode mode,
	                        const FormattingStyle& formatting,
	                        std::string& out_text,
	                        std::set<std::string>& rendered_graphic_ids,
	                        std::set<std::string>& seen_images,
	                        bool& out_encrypted,
	                        int depth = 0)
	{
		if (!graphic_node || depth > kMaxUofXmlDepth)
			return;
		std::string gid = uofAttr(graphic_node, "标识符");
		if (!gid.empty())
			rendered_graphic_ids.insert(gid);

		// UOF 1.x stores embedded OLE containers and raster image refs directly as attributes on <图形>.
		std::string ole_ref = uofAttr(graphic_node, "OLE数据");
		if (ole_ref.empty())
			ole_ref = uofAttr(graphic_node, "嵌入数据引用");
		if (ole_ref.empty())
			ole_ref = uofAttr(graphic_node, "嵌入数据");
		if (!ole_ref.empty())
			dispatchEmbeddedObjectByRef(ole_ref, zipfile, obj_map, mode, formatting, out_text, seen_images, out_encrypted);

		std::string other_ref = uofAttr(graphic_node, "其他对象");
		if (other_ref.empty())
			other_ref = uofAttr(graphic_node, "对象引用");
		if (!other_ref.empty() && other_ref != ole_ref)
		{
			std::map<std::string, UofObjectPayload>::const_iterator oit = obj_map.find(other_ref);
			if (oit != obj_map.end() && !isImageExtOrType(oit->second.data_type + oit->second.path))
			{
				std::string lt = toAsciiLowerStr(oit->second.data_type);
				if (ole_ref.empty() && lt != "emf" && lt != "wmf")
					dispatchEmbeddedObjectByRef(other_ref, zipfile, obj_map, mode, formatting, out_text, seen_images, out_encrypted);
			}
			else
			{
				dispatchImageFromZipOrObject("", other_ref, zipfile, obj_map, formatting, out_text, seen_images, out_encrypted);
			}
		}

		for (xmlNodePtr ch = graphic_node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string bn = uofBaseName(ch);
			if (bn == "文本")
			{
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					std::string sbn = uofBaseName(sub);
					if (sub->type == XML_ELEMENT_NODE && (sbn == "内容" || sbn == "文本内容"))
					{
						extractWordChildren(sub, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
					}
				}
			}
			else if (bn == "文本内容" || bn == "内容")
			{
				extractWordChildren(ch, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
			}
			else if (bn == "图片")
			{
				std::string img_path = uofAttr(ch, "路径");
				if (img_path.empty())
					img_path = uofAttr(ch, "图形路径");
				std::string obj_ref = uofAttr(ch, "其他对象");
				if (obj_ref.empty())
					obj_ref = uofAttr(ch, "对象引用");
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type != XML_ELEMENT_NODE)
						continue;
					std::string sbn = uofBaseName(sub);
					if (sbn == "路径" && img_path.empty())
						img_path = trimAscii(xmlNodeText(sub));
					else if ((sbn == "其他对象" || sbn == "数据") && obj_ref.empty())
						obj_ref = trimAscii(xmlNodeText(sub));
				}
				dispatchImageFromZipOrObject(img_path, obj_ref, zipfile, obj_map, formatting, out_text, seen_images, out_encrypted);
			}
			else if (bn == "图片数据引用")
			{
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type == XML_ELEMENT_NODE && uofBaseName(sub) == "嵌入图片数据引用")
					{
						std::string obj_ref = trimAscii(xmlNodeText(sub));
						dispatchImageFromZipOrObject("", obj_ref, zipfile, obj_map, formatting, out_text, seen_images, out_encrypted);
					}
				}
			}
			else if (bn == "链接嵌入对象")
			{
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type == XML_ELEMENT_NODE && uofBaseName(sub) == "嵌入")
					{
						std::string obj_ref = uofAttr(sub, "嵌入数据引用");
						if (obj_ref.empty())
							obj_ref = trimAscii(xmlNodeText(sub));
						dispatchEmbeddedObjectByRef(obj_ref, zipfile, obj_map, mode, formatting, out_text, seen_images, out_encrypted);
					}
				}
			}
			else if (bn == "图形" || bn == "单一图形" || bn == "组合图形" || bn == "组合图形集")
			{
				extractGraphicNode(ch, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
			}
			else if (bn == "组合列表" || bn == "属性")
			{
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type == XML_ELEMENT_NODE && (uofBaseName(sub) == "图形引用" || uofBaseName(sub) == "图形"))
					{
						std::string ref = uofAttr(sub, "标识符");
						if (ref.empty()) ref = trimAscii(xmlNodeText(sub));
						std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(ref);
						if (it != gmap.graphics.end() && rendered_graphic_ids.find(ref) == rendered_graphic_ids.end())
						{
							extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
						}
					}
				}
			}
		}
	}

	void extractRunContent(xmlNodePtr run_node,
	                       const UofGraphicMap& gmap,
	                       DocToTextUnzip* zipfile,
	                       const std::map<std::string, UofObjectPayload>& obj_map,
	                       XmlParseMode mode,
	                       const FormattingStyle& formatting,
	                       std::string& para_text,
	                       std::set<std::string>& rendered_graphic_ids,
	                       std::set<std::string>& seen_images,
	                       bool& out_encrypted,
	                       int depth = 0)
	{
		if (!run_node || depth > kMaxUofXmlDepth)
			return;
		for (xmlNodePtr ch = run_node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string bn = uofBaseName(ch);
			if (bn == "文本串")
			{
				para_text += xmlNodeText(ch);
			}
			else if (bn == "空格符")
			{
				int count = parseBoundedInt(uofAttr(ch, "个数"), 1, 1024, 1);
				para_text.append(static_cast<size_t>(count), ' ');
			}
			else if (bn == "制表符")
			{
				para_text += '\t';
			}
			else if (bn == "换行符" || bn == "分页符" || bn == "分栏符")
			{
				para_text += '\n';
			}
			else if (bn == "脚注" || bn == "尾注")
			{
				std::string note;
				extractWordChildren(ch, gmap, zipfile, obj_map, mode, formatting, note, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
				note = trimAscii(note);
				if (!note.empty())
					para_text += " [" + note + "]";
			}
			else if (bn == "锚点")
			{
				std::string gref = resolveAnchorGraphicRef(ch);
				if (!gref.empty())
				{
					std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(gref);
					if (it != gmap.graphics.end())
					{
						std::string gtxt;
						extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, gtxt, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
						gtxt = trimAscii(gtxt);
						if (!gtxt.empty())
						{
							if (!para_text.empty() && para_text[para_text.size() - 1] != '\n')
								para_text += '\n';
							para_text += gtxt;
						}
					}
				}
			}
			else if (bn == "域代码" || bn == "句属性" || bn == "格式")
			{
				// Skip formatting properties and raw field instruction codes
			}
			else if (bn == "图形" || bn == "单一图形" || bn == "组合图形")
			{
				std::string gtxt;
				extractGraphicNode(ch, gmap, zipfile, obj_map, mode, formatting, gtxt, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
				gtxt = trimAscii(gtxt);
				if (!gtxt.empty())
				{
					if (!para_text.empty() && para_text[para_text.size() - 1] != '\n')
						para_text += '\n';
					para_text += gtxt;
				}
			}
			else if (bn == "句" || bn == "文本句" || bn == "段落")
			{
				extractRunContent(ch, gmap, zipfile, obj_map, mode, formatting, para_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
			}
		}
	}

	void extractWordTable(xmlNodePtr table_node,
	                      const UofGraphicMap& gmap,
	                      DocToTextUnzip* zipfile,
	                      const std::map<std::string, UofObjectPayload>& obj_map,
	                      XmlParseMode mode,
	                      const FormattingStyle& formatting,
	                      std::string& out_text,
	                      std::set<std::string>& rendered_graphic_ids,
	                      std::set<std::string>& seen_images,
	                      bool& out_encrypted,
	                      int depth = 0)
	{
		if (!table_node || depth > kMaxUofXmlDepth)
			return;
		std::vector<svector> rows;
		for (xmlNodePtr r = table_node->children; r != NULL; r = r->next)
		{
			if (r->type != XML_ELEMENT_NODE || uofBaseName(r) != "行")
				continue;
			svector row_cells;
			for (xmlNodePtr c = r->children; c != NULL; c = c->next)
			{
				if (c->type != XML_ELEMENT_NODE || uofBaseName(c) != "单元格")
					continue;
				std::string cell_text;
				extractWordChildren(c, gmap, zipfile, obj_map, mode, formatting, cell_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
				while (!cell_text.empty() && cell_text[cell_text.size() - 1] == '\n')
					cell_text.erase(cell_text.size() - 1);
				row_cells.push_back(cell_text);
			}
			if (!row_cells.empty())
				rows.push_back(row_cells);
		}
		if (!rows.empty())
		{
			std::string formatted = formatTable(rows, formatting);
			appendParagraphBlock(out_text, formatted);
		}
	}

	void extractWordNode(xmlNodePtr node,
	                     const UofGraphicMap& gmap,
	                     DocToTextUnzip* zipfile,
	                     const std::map<std::string, UofObjectPayload>& obj_map,
	                     XmlParseMode mode,
	                     const FormattingStyle& formatting,
	                     std::string& out_text,
	                     std::set<std::string>& rendered_graphic_ids,
	                     std::set<std::string>& seen_images,
	                     bool& out_encrypted,
	                     int depth = 0)
	{
		if (!node || depth > kMaxUofXmlDepth)
			return;
		std::string bn = uofBaseName(node);
		if (bn == "段落")
		{
			std::string p;
			for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string cbn = uofBaseName(ch);
				if (cbn == "句" || cbn == "文本句")
				{
					extractRunContent(ch, gmap, zipfile, obj_map, mode, formatting, p, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
				}
				else if (cbn == "图形" || cbn == "单一图形" || cbn == "组合图形")
				{
					std::string gtxt;
					extractGraphicNode(ch, gmap, zipfile, obj_map, mode, formatting, gtxt, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
					gtxt = trimAscii(gtxt);
					if (!gtxt.empty())
						appendParagraphBlock(p, gtxt);
				}
				else if (cbn == "锚点")
				{
					std::string gref = resolveAnchorGraphicRef(ch);
					if (!gref.empty())
					{
						std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(gref);
						if (it != gmap.graphics.end())
						{
							std::string gtxt;
							extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, gtxt, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
							gtxt = trimAscii(gtxt);
							if (!gtxt.empty())
								appendParagraphBlock(p, gtxt);
						}
					}
				}
				else if (cbn == "空格符" || cbn == "制表符" || cbn == "换行符")
				{
					extractRunContent(node, gmap, zipfile, obj_map, mode, formatting, p, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
					break;
				}
				else if (cbn == "修订" || cbn == "脚注" || cbn == "尾注")
				{
					std::string inner;
					extractWordChildren(ch, gmap, zipfile, obj_map, mode, formatting, inner, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
					inner = trimAscii(inner);
					if (!inner.empty())
						p += inner;
				}
			}
			if (!p.empty())
			{
				out_text += p;
				if (out_text[out_text.size() - 1] != '\n')
					out_text += '\n';
			}
			else if (!out_text.empty() && out_text[out_text.size() - 1] != '\n')
			{
				out_text += '\n';
			}
		}
		else if (bn == "文字表")
		{
			extractWordTable(node, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
		}
		else if (bn == "分节")
		{
			// Extract headers and footers defined inside 节属性 (auxiliary content)
			for (xmlNodePtr ch = node->children; ch != NULL; ch = ch->next)
			{
				if (ch->type == XML_ELEMENT_NODE && uofBaseName(ch) == "节属性")
				{
					for (xmlNodePtr hf = ch->children; hf != NULL; hf = hf->next)
					{
						if (hf->type != XML_ELEMENT_NODE)
							continue;
						std::string hfn = uofBaseName(hf);
						if (hfn == "奇数页页眉" || hfn == "偶数页页眉" || hfn == "首页页眉" ||
						    hfn == "奇数页页脚" || hfn == "偶数页页脚" || hfn == "首页页脚" ||
						    hfn == "页眉" || hfn == "页脚")
						{
							extractWordChildren(hf, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
						}
					}
				}
			}
		}
		else if (bn == "锚点")
		{
			std::string gref = resolveAnchorGraphicRef(node);
			if (!gref.empty())
			{
				std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(gref);
				if (it != gmap.graphics.end())
					extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
			}
		}
		else if (bn == "段落属性" || bn == "文字表属性" || bn == "句属性" || bn == "单元格属性" || bn == "公用处理规则")
		{
			// Skip layout/styling metadata elements
		}
		else
		{
			extractWordChildren(node, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
		}
	}

	void extractWordChildren(xmlNodePtr container,
	                         const UofGraphicMap& gmap,
	                         DocToTextUnzip* zipfile,
	                         const std::map<std::string, UofObjectPayload>& obj_map,
	                         XmlParseMode mode,
	                         const FormattingStyle& formatting,
	                         std::string& out_text,
	                         std::set<std::string>& rendered_graphic_ids,
	                         std::set<std::string>& seen_images,
	                         bool& out_encrypted,
	                         int depth = 0)
	{
		if (!container || depth > kMaxUofXmlDepth)
			return;
		for (xmlNodePtr ch = container->children; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE)
				extractWordNode(ch, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
		}
	}

	std::string extractSpreadsheetCell(xmlNodePtr cell_node,
	                                   const UofSharedStrings& shared_strings,
	                                   const UofGraphicMap& gmap,
	                                   DocToTextUnzip* zipfile,
	                                   const std::map<std::string, UofObjectPayload>& obj_map,
	                                   XmlParseMode mode,
	                                   const FormattingStyle& formatting,
	                                   std::set<std::string>& rendered_graphic_ids,
	                                   std::set<std::string>& seen_images,
	                                   bool& out_encrypted)
	{
		std::string cell_type = uofAttr(cell_node, "类型", "lx");
		std::string value_text;
		std::string formula_text;

		for (xmlNodePtr ch = cell_node->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string bn = uofBaseName(ch);
			if (bn == "数据" || bn == "值" || bn == "z")
			{
				// Check if cell carries rich <字:段落>/<字:句>/<字:文本串> children
				bool has_rich = false;
				std::string rich;
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type == XML_ELEMENT_NODE)
					{
						std::string sbn = uofBaseName(sub);
						if (sbn == "段落" || sbn == "句" || sbn == "文本句" || sbn == "文本串")
						{
							has_rich = true;
							if (sbn == "文本串")
								rich += xmlNodeText(sub);
							else if (sbn == "句" || sbn == "文本句")
								extractRunContent(sub, gmap, zipfile, obj_map, mode, formatting, rich, rendered_graphic_ids, seen_images, out_encrypted, 0);
							else
								extractWordNode(sub, gmap, zipfile, obj_map, mode, formatting, rich, rendered_graphic_ids, seen_images, out_encrypted, 0);
						}
					}
				}
				if (has_rich)
				{
					while (!rich.empty() && rich[rich.size() - 1] == '\n')
						rich.erase(rich.size() - 1);
					value_text = rich;
				}
				else
				{
					std::string raw = trimAscii(xmlNodeText(ch));
					if (cell_type == "shared-text" && !raw.empty())
					{
						std::map<std::string, std::string>::const_iterator sid_it = shared_strings.by_id.find(raw);
						if (sid_it != shared_strings.by_id.end())
						{
							value_text = sid_it->second;
						}
						else
						{
							char* endp = NULL;
							long idx = std::strtol(raw.c_str(), &endp, 10);
							if (endp != raw.c_str() && *endp == '\0' && idx >= 0 && static_cast<size_t>(idx) < shared_strings.by_index.size())
								value_text = shared_strings.by_index[static_cast<size_t>(idx)];
							else
								value_text = raw;
						}
					}
					else
					{
						value_text = raw;
					}
				}
			}
			else if (bn == "公式")
			{
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type == XML_ELEMENT_NODE && uofBaseName(sub) == "公式文本")
						formula_text = trimAscii(xmlNodeText(sub));
				}
				if (formula_text.empty())
					formula_text = trimAscii(xmlNodeText(ch));
			}
			else if (bn == "单一图形引用")
			{
				std::string gref = uofAttr(ch, "标识符");
				if (gref.empty()) gref = trimAscii(xmlNodeText(ch));
				std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(gref);
				if (it != gmap.graphics.end())
					extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, value_text, rendered_graphic_ids, seen_images, out_encrypted, 0);
			}
		}

		return !value_text.empty() ? value_text : formula_text;
	}

	void extractSpreadsheetWorksheet(xmlNodePtr ws_node,
	                                 const std::string& fallback_name,
	                                 const UofSharedStrings& shared_strings,
	                                 const UofGraphicMap& gmap,
	                                 DocToTextUnzip* zipfile,
	                                 const std::map<std::string, UofObjectPayload>& obj_map,
	                                 XmlParseMode mode,
	                                 const FormattingStyle& formatting,
	                                 std::string& out_text,
	                                 std::set<std::string>& rendered_graphic_ids,
	                                 std::set<std::string>& seen_images,
	                                 bool& out_encrypted)
	{
		std::string sheet_name = uofAttr(ws_node, "名称");
		if (sheet_name.empty())
			sheet_name = fallback_name;

		std::vector<svector> rows;
		std::string hf_text;
		std::string anchored_text;

		for (xmlNodePtr sec = ws_node->children; sec != NULL; sec = sec->next)
		{
			if (sec->type != XML_ELEMENT_NODE)
				continue;
			std::string sbn = uofBaseName(sec);
			if (sbn == "工作表内容")
			{
				for (xmlNodePtr item = sec->children; item != NULL; item = item->next)
				{
					if (item->type != XML_ELEMENT_NODE)
						continue;
					std::string ibn = uofBaseName(item);
					if (ibn == "行" || ibn == "h")
					{
						std::map<int, std::string> col_vals;
						int max_col = 0;
						int next_col = 1;
						for (xmlNodePtr cell = item->children; cell != NULL; cell = cell->next)
						{
							if (cell->type != XML_ELEMENT_NODE)
								continue;
							std::string cbn = uofBaseName(cell);
							if (cbn != "单元格" && cbn != "dyg")
								continue;
							std::string col_str = uofAttr(cell, "列号", "lh");
							int col_num = next_col;
							if (!col_str.empty())
							{
								char* endp = NULL;
								long parsed_col = std::strtol(col_str.c_str(), &endp, 10);
								if (endp != col_str.c_str())
								{
									if (parsed_col < 0 || parsed_col > static_cast<long>(kMaxUofCols))
										continue;
									long one_based = parsed_col + (cbn == "dyg" ? 1L : 0L);
									if (one_based <= 0 || one_based > static_cast<long>(kMaxUofCols))
										continue;
									col_num = static_cast<int>(one_based);
								}
							}
							if (col_num <= 0 || col_num > kMaxUofCols)
								continue;
							next_col = col_num + 1;
							std::string val = extractSpreadsheetCell(
								cell, shared_strings, gmap, zipfile, obj_map, mode, formatting, rendered_graphic_ids, seen_images, out_encrypted);
							if (!val.empty())
							{
								col_vals[col_num] = val;
								if (col_num > max_col)
									max_col = col_num;
							}
						}
						if (!col_vals.empty())
						{
							// Trim trailing empty cells; keep intermediate sparse gaps clean
							svector row;
							int min_col = col_vals.begin()->first;
							int clamped_max_col = std::min(max_col, kMaxUofCols);
							for (int c = 1; c <= clamped_max_col; ++c)
							{
								std::map<int, std::string>::const_iterator it = col_vals.find(c);
								if (it != col_vals.end())
									row.push_back(it->second);
								else if (c >= min_col)
									row.push_back("");
							}
							if (!row.empty())
								rows.push_back(row);
						}
					}
					else if (ibn == "锚点")
					{
						std::string gref = resolveAnchorGraphicRef(item);
						std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(gref);
						if (it != gmap.graphics.end())
							extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, anchored_text, rendered_graphic_ids, seen_images, out_encrypted, 0);
					}
				}
			}
			else if (sbn == "工作表属性" || sbn == "全局设置")
			{
				for (xmlNodePtr ps = sec->children; ps != NULL; ps = ps->next)
				{
					if (ps->type == XML_ELEMENT_NODE && uofBaseName(ps) == "页面设置")
					{
						for (xmlNodePtr ch = ps->children; ch != NULL; ch = ch->next)
						{
							if (ch->type == XML_ELEMENT_NODE && (uofBaseName(ch) == "页眉页脚" || uofBaseName(ch) == "页眉" || uofBaseName(ch) == "页脚"))
							{
								extractWordChildren(ch, gmap, zipfile, obj_map, mode, formatting, hf_text, rendered_graphic_ids, seen_images, out_encrypted, 0);
							}
						}
					}
				}
			}
		}

		if (!rows.empty() || !anchored_text.empty() || !hf_text.empty())
		{
			if (!sheet_name.empty())
				appendParagraphBlock(out_text, sheet_name);
			if (!rows.empty())
				appendParagraphBlock(out_text, formatTable(rows, formatting));
			if (!anchored_text.empty())
				appendParagraphBlock(out_text, anchored_text);
			if (!hf_text.empty())
				appendParagraphBlock(out_text, hf_text);
		}
	}

	void extractPresentationDoc(xmlNodePtr pres_root,
	                            const UofGraphicMap& gmap,
	                            DocToTextUnzip* zipfile,
	                            const std::map<std::string, UofObjectPayload>& obj_map,
	                            XmlParseMode mode,
	                            const FormattingStyle& formatting,
	                            std::string& out_text,
	                            std::set<std::string>& rendered_graphic_ids,
	                            std::set<std::string>& seen_images,
	                            bool& out_encrypted,
	                            int depth = 0)
	{
		if (!pres_root || depth > kMaxUofXmlDepth)
			return;
		// Collect slide headers/footers table by ID so we can resolve slide/@页眉页脚引用
		std::map<std::string, std::string> hf_by_id;
		xmlNodePtr slides_container = NULL;

		for (xmlNodePtr ch = pres_root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			std::string bn = uofBaseName(ch);
			if (bn == "幻灯片集")
			{
				slides_container = ch;
			}
			else if (bn == "主体")
			{
				extractPresentationDoc(ch, gmap, zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, out_encrypted, depth + 1);
				return;
			}
			else if (bn == "幻灯片页眉页脚集" || bn == "页眉页脚集")
			{
				for (xmlNodePtr hf = ch->children; hf != NULL; hf = hf->next)
				{
					if (hf->type != XML_ELEMENT_NODE)
						continue;
					std::string hfid = uofAttr(hf, "标识符");
					std::string hftext;
					for (xmlNodePtr sub = hf->children; sub != NULL; sub = sub->next)
					{
						if (sub->type != XML_ELEMENT_NODE)
							continue;
						std::string sbn = uofBaseName(sub);
						if (sbn == "页眉" || sbn == "页脚" || sbn == "日期和时间")
						{
							std::string v = trimAscii(xmlNodeText(sub));
							if (!v.empty())
								appendParagraphBlock(hftext, v);
						}
					}
					if (!hfid.empty() && !hftext.empty())
						hf_by_id[hfid] = hftext;
				}
			}
		}

		if (!slides_container)
			return;

		for (xmlNodePtr slide = slides_container->children; slide != NULL; slide = slide->next)
		{
			if (slide->type != XML_ELEMENT_NODE || uofBaseName(slide) != "幻灯片")
				continue;
			std::string slide_text;
			std::string notes_text;
			for (xmlNodePtr ch = slide->children; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE)
					continue;
				std::string cbn = uofBaseName(ch);
				if (cbn == "页面内容路径")
				{
					std::string gpath = resolveZipPath("", trimAscii(xmlNodeText(ch)));
					if (zipfile && !gpath.empty())
					{
						std::string gxml;
						bool g_enc = false;
						if (readZipEntryAuto(*zipfile, gpath, m_has_password, m_password, gxml, g_enc))
						{
							XmlDocGuard sgdoc(parseXmlBuffer(gxml, mode, m_manage_xml_parser));
							xmlNodePtr sgroot = sgdoc.doc ? xmlDocGetRootElement(sgdoc.doc) : NULL;
							for (xmlNodePtr gn = sgroot ? sgroot->children : NULL; gn != NULL; gn = gn->next)
							{
								if (gn->type == XML_ELEMENT_NODE)
									extractGraphicNode(gn, gmap, zipfile, obj_map, mode, formatting, slide_text, rendered_graphic_ids, seen_images, out_encrypted, 0);
							}
						}
						else if (g_enc)
						{
							out_encrypted = true;
						}
					}
				}
				else if (cbn == "锚点")
				{
					std::string gref = resolveAnchorGraphicRef(ch);
					if (!gref.empty())
					{
						std::map<std::string, xmlNodePtr>::const_iterator it = gmap.graphics.find(gref);
						if (it != gmap.graphics.end())
							extractGraphicNode(it->second, gmap, zipfile, obj_map, mode, formatting, slide_text, rendered_graphic_ids, seen_images, out_encrypted, 0);
					}
				}
				else if (cbn == "幻灯片备注")
				{
					extractWordChildren(ch, gmap, zipfile, obj_map, mode, formatting, notes_text, rendered_graphic_ids, seen_images, out_encrypted, 0);
				}
			}
			std::string hf_ref = uofAttr(slide, "页眉页脚引用");
			if (!hf_ref.empty() && hf_by_id.count(hf_ref))
				appendParagraphBlock(slide_text, hf_by_id[hf_ref]);
			if (slide_text.empty())
			{
				std::string sname = trimAscii(uofAttr(slide, "名称"));
				if (!sname.empty())
					appendParagraphBlock(slide_text, sname);
			}
			if (!notes_text.empty())
				appendParagraphBlock(slide_text, notes_text);
			if (!slide_text.empty())
				appendParagraphBlock(out_text, slide_text);
		}
	}

	bool hasUofSecurityEncryption(DocToTextUnzip& zipfile,
	                              XmlParseMode mode,
	                              bool& out_zip_encrypted)
	{
		if (zipfile.exists("security/encryptedData.bin") || zipfile.exists("security/encryption.xml"))
			return true;
		std::string sec_xml;
		bool enc = false;
		if (readZipEntryAuto(zipfile, "security/security.xml", m_has_password, m_password, sec_xml, enc))
		{
			XmlDocGuard sdoc(parseXmlBuffer(sec_xml, mode, m_manage_xml_parser));
			xmlNodePtr sroot = sdoc.doc ? xmlDocGetRootElement(sdoc.doc) : NULL;
			for (xmlNodePtr ch = sroot ? sroot->children : NULL; ch != NULL; ch = ch->next)
			{
				if (ch->type == XML_ELEMENT_NODE && uofBaseName(ch) == "加密")
					return true;
			}
		}
		else if (enc)
		{
			out_zip_encrypted = true;
			return true;
		}
		return false;
	}

	xmlNodePtr findSubtreeNodeByLocalName(xmlNodePtr root, const char* target, int depth = 0)
	{
		if (!root || !target || depth > kMaxUofXmlDepth)
			return NULL;
		for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
		{
			if (ch->type != XML_ELEMENT_NODE)
				continue;
			if (uofBaseName(ch) == target)
				return ch;
			xmlNodePtr found = findSubtreeNodeByLocalName(ch, target, depth + 1);
			if (found)
				return found;
		}
		return NULL;
	}

	bool parseYozoEncryptionXml(const std::string& xml,
	                            XmlParseMode mode,
	                            YozoEncryptionParams& out)
	{
		XmlDocGuard doc(parseXmlBuffer(xml, mode, m_manage_xml_parser));
		xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
		if (!root)
			return false;

		xmlNodePtr key_node = findSubtreeNodeByLocalName(root, "加密密钥");
		xmlNodePtr verify_node = findSubtreeNodeByLocalName(root, "密码校验值");

		if (key_node)
		{
			xmlNodePtr em = findSubtreeNodeByLocalName(key_node, "EncryptionMethod");
			if (em)
			{
				std::string alg = toAsciiLowerStr(xmlAttrValue(em, "Algorithm"));
				if (!alg.empty() && alg.find("sm4") == std::string::npos)
					return false;
			}
			xmlNodePtr ks = findSubtreeNodeByLocalName(key_node, "KeySize");
			if (ks)
			{
				int kbits = parseBoundedInt(trimAscii(xmlNodeText(ks)), 1, 1024, 0);
				if (kbits != 128)
					return false;
			}
		}
		if (verify_node)
		{
			xmlNodePtr dm = findSubtreeNodeByLocalName(verify_node, "DigestMethod");
			if (dm)
			{
				std::string alg = toAsciiLowerStr(xmlAttrValue(dm, "Algorithm"));
				if (!alg.empty() && alg.find("sm3") == std::string::npos)
					return false;
			}
		}

		xmlNodePtr cv_node = findSubtreeNodeByLocalName(key_node ? key_node : root, "CipherValue");
		xmlNodePtr es_node = findSubtreeNodeByLocalName(root, "加密盐值");
		xmlNodePtr it_node = findSubtreeNodeByLocalName(root, "迭代运算次数");
		xmlNodePtr ps_node = findSubtreeNodeByLocalName(root, "密码盐值");
		xmlNodePtr dv_node = findSubtreeNodeByLocalName(verify_node ? verify_node : root, "DigestValue");
		if (!cv_node || !es_node || !it_node || !ps_node || !dv_node)
			return false;

		std::string iter_str = trimAscii(xmlNodeText(it_node));
		char* endp = NULL;
		long iter_val = std::strtol(iter_str.c_str(), &endp, 10);
		if (iter_str.empty() || endp == iter_str.c_str() || *endp != '\0' ||
		    iter_val < 1L || iter_val > static_cast<long>(kMaxYozoIterations))
		{
			return false;
		}
		out.iterations = static_cast<uint32_t>(iter_val);

		if (!base64Decode(trimAscii(xmlNodeText(cv_node)), out.cipher_value) ||
		    !base64Decode(trimAscii(xmlNodeText(es_node)), out.enc_salt) ||
		    !base64Decode(trimAscii(xmlNodeText(ps_node)), out.pwd_salt) ||
		    !base64Decode(trimAscii(xmlNodeText(dv_node)), out.digest_value))
		{
			return false;
		}

		return out.cipher_value.size() == SM4_KEY_SIZE &&
		       out.enc_salt.size() == SM4_BLOCK_SIZE &&
		       out.pwd_salt.size() == SM4_BLOCK_SIZE &&
		       out.digest_value.size() == SM3_DIGEST_SIZE;
	}

	bool decryptYozoEncryptedPackage(const YozoEncryptionParams& p,
	                                 const std::string& enc_data,
	                                 const std::string& password,
	                                 std::string& out_plain_zip,
	                                 bool& out_wrong_password)
	{
		out_plain_zip.clear();
		out_wrong_password = false;

		std::vector<uint8_t> pwd_u16;
		ScopedSecretVec pwd_u16_guard(pwd_u16);
		utf8ToUtf16LeBytes(password, pwd_u16);

		uint8_t h[SM3_DIGEST_SIZE];
		uint8_t vdig[SM3_DIGEST_SIZE];
		uint8_t kek[SM3_DIGEST_SIZE];
		uint8_t kek_iv[SM3_DIGEST_SIZE];
		uint8_t cek[SM4_KEY_SIZE];
		SM3_CTX sm3_ctx;
		SM4_KEY k_kek;
		SM4_KEY k_cek;

		auto wipe_all = [&]() {
			gmssl_secure_clear(h, sizeof(h));
			gmssl_secure_clear(vdig, sizeof(vdig));
			gmssl_secure_clear(kek, sizeof(kek));
			gmssl_secure_clear(kek_iv, sizeof(kek_iv));
			gmssl_secure_clear(cek, sizeof(cek));
			gmssl_secure_clear(&sm3_ctx, sizeof(sm3_ctx));
			gmssl_secure_clear(&k_kek, sizeof(k_kek));
			gmssl_secure_clear(&k_cek, sizeof(k_cek));
		};

		sm3_init(&sm3_ctx);
		sm3_update(&sm3_ctx, p.pwd_salt.data(), p.pwd_salt.size());
		if (!pwd_u16.empty())
			sm3_update(&sm3_ctx, pwd_u16.data(), pwd_u16.size());
		sm3_finish(&sm3_ctx, h);

		for (uint32_t i = 0; i < p.iterations; ++i)
		{
			uint8_t sb[4];
			yozoSboxLe32(i, sb);
			sm3_init(&sm3_ctx);
			sm3_update(&sm3_ctx, sb, sizeof(sb));
			sm3_update(&sm3_ctx, h, sizeof(h));
			sm3_finish(&sm3_ctx, h);
		}

		sm3_init(&sm3_ctx);
		sm3_update(&sm3_ctx, h, sizeof(h));
		sm3_update(&sm3_ctx, kYozoCVerify, sizeof(kYozoCVerify));
		sm3_finish(&sm3_ctx, vdig);
		if (gmssl_secure_memcmp(vdig, p.digest_value.data(), SM3_DIGEST_SIZE) != 0)
		{
			wipe_all();
			out_wrong_password = true;
			return false;
		}

		if (enc_data.size() < 8u)
		{
			wipe_all();
			return false;
		}
		uint64_t orig_len64 = 0;
		for (int b = 0; b < 8; ++b)
			orig_len64 |= static_cast<uint64_t>(static_cast<uint8_t>(enc_data[b])) << (b * 8);
		if (orig_len64 == 0 || orig_len64 > static_cast<uint64_t>(kMaxUofDecryptedZipBytes))
		{
			wipe_all();
			return false;
		}
		size_t orig_len = static_cast<size_t>(orig_len64);
		size_t num_chunks = (orig_len + kYozoChunkSize - 1u) / kYozoChunkSize;
		size_t tail_len = orig_len % kYozoChunkSize;
		if (num_chunks > (enc_data.size() - 8u) / kYozoChunkSize)
		{
			wipe_all();
			return false;
		}

		sm3_init(&sm3_ctx);
		sm3_update(&sm3_ctx, h, sizeof(h));
		sm3_update(&sm3_ctx, kYozoCKey, sizeof(kYozoCKey));
		sm3_finish(&sm3_ctx, kek);

		sm3_init(&sm3_ctx);
		sm3_update(&sm3_ctx, h, sizeof(h));
		sm3_update(&sm3_ctx, kYozoCIV, sizeof(kYozoCIV));
		sm3_finish(&sm3_ctx, kek_iv);

		sm4_set_encrypt_key(&k_kek, kek);
		uint8_t cfb_iv[SM4_BLOCK_SIZE];
		std::memcpy(cfb_iv, kek_iv, sizeof(cfb_iv));
		sm4_cfb_decrypt(&k_kek, SM4_CFB_128, cfb_iv, p.cipher_value.data(), SM4_KEY_SIZE, cek);
		gmssl_secure_clear(cfb_iv, sizeof(cfb_iv));

		sm4_set_encrypt_key(&k_cek, cek);
		out_plain_zip.resize(orig_len);
		uint8_t plain_blk[kYozoChunkSize];
		const uint8_t* enc_ptr = reinterpret_cast<const uint8_t*>(enc_data.data()) + 8u;
		for (size_t idx = 0; idx < num_chunks; ++idx)
		{
			uint8_t sb[4];
			uint8_t civ[SM3_DIGEST_SIZE];
			yozoSboxLe32(static_cast<uint32_t>(idx), sb);
			sm3_init(&sm3_ctx);
			sm3_update(&sm3_ctx, p.enc_salt.data(), p.enc_salt.size());
			sm3_update(&sm3_ctx, sb, sizeof(sb));
			sm3_finish(&sm3_ctx, civ);

			uint8_t ofb_iv[SM4_BLOCK_SIZE];
			std::memcpy(ofb_iv, civ, sizeof(ofb_iv));
			sm4_ofb_encrypt(&k_cek, ofb_iv, enc_ptr + idx * kYozoChunkSize, kYozoChunkSize, plain_blk);
			size_t copy_n = (idx + 1u == num_chunks && tail_len > 0) ? tail_len : kYozoChunkSize;
			std::memcpy(&out_plain_zip[idx * kYozoChunkSize], plain_blk, copy_n);
			gmssl_secure_clear(civ, sizeof(civ));
			gmssl_secure_clear(ofb_iv, sizeof(ofb_iv));
		}
		gmssl_secure_clear(plain_blk, sizeof(plain_blk));
		wipe_all();
		return true;
	}

	bool openResolvedUofZip(DocToTextUnzip& zipfile,
	                        std::string& decrypted_zip_backing,
	                        XmlParseMode mode,
	                        bool& out_encrypted)
	{
		out_encrypted = false;
		decrypted_zip_backing.clear();

		if (!openZipSource(m_buffer ? NULL : &m_file_name, m_buffer, m_buffer_size, zipfile, *m_log_stream))
			return false;

		if (zipfile.exists("security/encryption.xml") && zipfile.exists("security/encryptedData.bin"))
		{
			if (!m_has_password)
			{
				out_encrypted = true;
				zipfile.close();
				return false;
			}
			std::string enc_xml;
			std::string enc_data;
			bool xml_enc = false;
			bool data_enc = false;
			static const size_t kMaxEncXmlBytes = static_cast<size_t>(1) * 1024u * 1024u;
			static const size_t kMaxEncBinBytes = kMaxUofDecryptedZipBytes + kYozoChunkSize + 8u;
			if (!readZipEntryBounded(zipfile, "security/encryption.xml", m_has_password, m_password, kMaxEncXmlBytes, enc_xml, xml_enc) ||
			    !readZipEntryBounded(zipfile, "security/encryptedData.bin", m_has_password, m_password, kMaxEncBinBytes, enc_data, data_enc))
			{
				out_encrypted = true;
				zipfile.close();
				return false;
			}
			YozoEncryptionParams params;
			if (!parseYozoEncryptionXml(enc_xml, mode, params))
			{
				out_encrypted = true;
				zipfile.close();
				return false;
			}
			bool wrong_pw = false;
			if (!decryptYozoEncryptedPackage(params, enc_data, m_password, decrypted_zip_backing, wrong_pw))
			{
				if (!decrypted_zip_backing.empty())
					gmssl_secure_clear(&decrypted_zip_backing[0], decrypted_zip_backing.size());
				decrypted_zip_backing.clear();
				out_encrypted = wrong_pw;
				zipfile.close();
				return false;
			}
			zipfile.close();
			if (!openZipSource(NULL, decrypted_zip_backing.data(), decrypted_zip_backing.size(), zipfile, *m_log_stream))
			{
				if (!decrypted_zip_backing.empty())
					gmssl_secure_clear(&decrypted_zip_backing[0], decrypted_zip_backing.size());
				decrypted_zip_backing.clear();
				return false;
			}
			return true;
		}

		bool zip_enc = false;
		if (hasUofSecurityEncryption(zipfile, mode, zip_enc))
		{
			out_encrypted = true;
			zipfile.close();
			return false;
		}
		return true;
	}
};

UOFParser::UOFParser(const std::string& file_name)
{
	impl = new Implementation();
	impl->m_file_name = file_name;
}

UOFParser::UOFParser(const char* buffer, size_t size)
{
	impl = new Implementation();
	impl->m_file_name = "Memory buffer";
	impl->m_buffer = buffer;
	impl->m_buffer_size = size;
}

UOFParser::~UOFParser()
{
	if (!impl->m_password.empty())
		gmssl_secure_clear(&impl->m_password[0], impl->m_password.size());
	delete impl;
}

void UOFParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void UOFParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void UOFParser::setManageXmlParser(bool manage)
{
	impl->m_manage_xml_parser = manage;
}

void UOFParser::setImageParserCallback(ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void UOFParser::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

bool UOFParser::isUOF()
{
	impl->m_error = false;
	impl->m_encrypted = false;

	if (impl->sourceHasZipMagic())
	{
		DocToTextUnzip zipfile;
		if (!openZipSource(impl->m_buffer ? NULL : &impl->m_file_name, impl->m_buffer, impl->m_buffer_size, zipfile, *impl->m_log_stream))
			return false;

		std::string uof_xml;
		bool enc = false;
		if (readZipEntryAuto(zipfile, "uof.xml", impl->m_has_password, impl->m_password, uof_xml, enc))
		{
			bool sec_enc = impl->hasUofSecurityEncryption(zipfile, PARSE_XML, enc);
			impl->m_encrypted = sec_enc || enc;
			zipfile.close();
			if (hasUofNamespaceText(uof_xml))
				return true;
			XmlDocGuard doc(parseXmlBuffer(uof_xml, PARSE_XML, impl->m_manage_xml_parser));
			xmlNodePtr root = doc.doc ? xmlDocGetRootElement(doc.doc) : NULL;
			return root && (uofBaseName(root) == "UOF" || isUofNamespaceHref(xmlNsHref(root)));
		}
		if (enc)
		{
			impl->m_encrypted = true;
			zipfile.close();
			return true;
		}
		// Fallback for UOF ZIP lacking uof.xml (e.g. encrypted package with /security/encryptedData.bin + _meta/meta.xml)
		if (zipfile.exists("_meta/meta.xml") || zipfile.exists("security/encryptedData.bin"))
		{
			std::string meta_xml;
			bool m_enc = false;
			if (readZipEntryAuto(zipfile, "_meta/meta.xml", impl->m_has_password, impl->m_password, meta_xml, m_enc) &&
			    hasUofNamespaceText(meta_xml))
			{
				impl->m_encrypted = impl->hasUofSecurityEncryption(zipfile, PARSE_XML, enc);
				zipfile.close();
				return true;
			}
			if (zipfile.exists("security/encryptedData.bin") && zipfile.exists("security/encryption.xml"))
			{
				std::string enc_xml;
				bool ee = false;
				if (readZipEntryAuto(zipfile, "security/encryption.xml", impl->m_has_password, impl->m_password, enc_xml, ee) &&
				    hasUofNamespaceText(enc_xml))
				{
					impl->m_encrypted = true;
					zipfile.close();
					return true;
				}
			}
		}
		zipfile.close();
		return false;
	}

	// Flat XML check (UOF 1.0 / 1.1)
	std::string prefix;
	if (impl->m_buffer != NULL && impl->m_buffer_size > 0)
		prefix.assign(impl->m_buffer, std::min<size_t>(impl->m_buffer_size, 8192));
	else if (!readFilePrefix(impl->m_file_name, prefix, 8192))
		return false;

	if (!isXmlPrefixBuffer(prefix.data(), prefix.size()))
		return false;
	if (hasUofNamespaceText(prefix) || prefix.find("<uof:UOF") != std::string::npos)
		return true;
	return false;
}

bool UOFParser::isEncryptedFile()
{
	bool is_uof = isUOF();
	if (!impl->sourceHasZipMagic())
		return impl->m_encrypted;
	if (!is_uof && !impl->m_encrypted)
		return false;
	if (impl->m_encrypted && !impl->m_has_password)
		return true;

	std::string backing;
	ScopedSecretString backing_guard(backing);
	DocToTextUnzip zipfile;
	bool enc = false;
	if (impl->openResolvedUofZip(zipfile, backing, PARSE_XML, enc))
	{
		bool still_enc = false;
		if (zipfile.hasEncryptedEntries())
		{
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
						still_enc = true;
						break;
					}
				}
			}
		}
		zipfile.close();
		impl->m_encrypted = still_enc;
	}
	else
	{
		impl->m_encrypted = enc;
	}
	return impl->m_encrypted;
}

void UOFParser::getLinks(std::vector<Link>& links)
{
	links = impl->m_links;
}

std::string UOFParser::plainText(XmlParseMode mode, FormattingStyle& formatting)
{
	impl->m_error = false;
	impl->m_encrypted = false;
	impl->m_links.clear();

	std::string out_text;
	std::set<std::string> rendered_graphic_ids;
	std::set<std::string> seen_images;

	if (impl->sourceHasZipMagic())
	{
		std::string decrypted_zip_backing;
		ScopedSecretString decrypted_zip_guard(decrypted_zip_backing);
		DocToTextUnzip zipfile;
		bool enc = false;
		if (!impl->openResolvedUofZip(zipfile, decrypted_zip_backing, mode, enc))
		{
			impl->m_encrypted = enc;
			impl->m_error = true;
			return "";
		}

		// Load uof.xml (for mimetype, user names, & worksheet summary names)
		std::string uof_xml;
		std::map<std::string, std::string> sheet_names;
		std::map<std::string, std::string> sheet_path_names;
		std::map<std::string, std::string> user_names;
		std::string doc_mimetype;
		if (readZipEntryAuto(zipfile, "uof.xml", impl->m_has_password, impl->m_password, uof_xml, enc))
		{
			XmlDocGuard udoc(parseXmlBuffer(uof_xml, mode, impl->m_manage_xml_parser));
			xmlNodePtr uroot = udoc.doc ? xmlDocGetRootElement(udoc.doc) : NULL;
			if (uroot)
			{
				doc_mimetype = uofAttr(uroot, "mimetype");
				for (xmlNodePtr ch = uroot->children; ch != NULL; ch = ch->next)
				{
					if (ch->type != XML_ELEMENT_NODE)
						continue;
					std::string cbn = uofBaseName(ch);
					if (cbn == "概览")
					{
						for (xmlNodePtr st = ch->children; st != NULL; st = st->next)
						{
							if (st->type == XML_ELEMENT_NODE && uofBaseName(st) == "工作表统计")
							{
								for (xmlNodePtr sm = st->children; sm != NULL; sm = sm->next)
								{
									if (sm->type == XML_ELEMENT_NODE && uofBaseName(sm) == "工作表摘要")
									{
										std::string sid = uofAttr(sm, "标识符");
										std::string sname = uofAttr(sm, "名称");
										if (!sid.empty() && !sname.empty())
											sheet_names[sid] = sname;
									}
								}
							}
						}
					}
					else if (cbn == "用户集")
					{
						for (xmlNodePtr u = ch->children; u != NULL; u = u->next)
						{
							if (u->type == XML_ELEMENT_NODE && uofBaseName(u) == "用户")
							{
								std::string uid = uofAttr(u, "标识符");
								std::string uname = uofAttr(u, "姓名");
								if (!uid.empty() && !uname.empty())
									user_names[uid] = uname;
							}
						}
					}
				}
			}
		}
		else if (enc)
		{
			impl->m_encrypted = true;
			impl->m_error = true;
			zipfile.close();
			return "";
		}

		// Enumerate zip files for graphics, sharedStrings, worksheets, comments, hyperlinks, objectData
		std::vector<std::string> all_files;
		zipfile.getFileList(all_files);

		UofGraphicMap gmap;
		std::vector<std::string> graphic_files;
		std::vector<std::string> sheet_files;
		for (size_t i = 0; i < all_files.size(); ++i)
		{
			const std::string& fn = all_files[i];
			std::string lfn = toAsciiLowerStr(fn);
			if (lfn == "graphics.xml" ||
			    (lfn.compare(0, 9, "graphics/") == 0 && lfn.size() > 4 && lfn.compare(lfn.size() - 4, 4, ".xml") == 0) ||
			    (lfn.compare(0, 11, "worksheets/") == 0 && lfn.find("/graphics.xml") != std::string::npos))
			{
				graphic_files.push_back(fn);
			}
			else if (lfn.compare(0, 11, "worksheets/") == 0 && lfn.find("/content.xml") != std::string::npos)
			{
				sheet_files.push_back(fn);
			}
		}
		std::sort(sheet_files.begin(), sheet_files.end(), [](const std::string& a, const std::string& b) {
			return parseSheetNumberSuffix(a) < parseSheetNumberSuffix(b);
		});

		for (size_t i = 0; i < graphic_files.size(); ++i)
		{
			std::string gxml;
			bool g_enc = false;
			if (readZipEntryAuto(zipfile, graphic_files[i], impl->m_has_password, impl->m_password, gxml, g_enc))
			{
				xmlDocPtr gdoc = parseXmlBuffer(gxml, mode, impl->m_manage_xml_parser);
				if (gdoc)
				{
					gmap.owned_docs.push_back(gdoc);
					impl->collectGraphicsFromSubtree(xmlDocGetRootElement(gdoc), gmap);
				}
			}
			else if (g_enc)
			{
				impl->m_encrypted = true;
			}
		}

		// Load objectData.xml if present
		std::map<std::string, UofObjectPayload> obj_map;
		std::string obj_xml;
		bool o_enc = false;
		if (readZipEntryAuto(zipfile, "objectData.xml", impl->m_has_password, impl->m_password, obj_xml, o_enc))
		{
			XmlDocGuard odoc(parseXmlBuffer(obj_xml, mode, impl->m_manage_xml_parser));
			if (odoc.doc)
				impl->collectObjects(xmlDocGetRootElement(odoc.doc), obj_map);
		}
		else if (o_enc)
		{
			impl->m_encrypted = true;
		}

		// Load sharedStrings.xml (UOF 3.0)
		UofSharedStrings shared_strings;
		std::string ss_xml;
		bool ss_enc = false;
		if (readZipEntryAuto(zipfile, "sharedStrings.xml", impl->m_has_password, impl->m_password, ss_xml, ss_enc))
		{
			XmlDocGuard sdoc(parseXmlBuffer(ss_xml, mode, impl->m_manage_xml_parser));
			xmlNodePtr sroot = sdoc.doc ? xmlDocGetRootElement(sdoc.doc) : NULL;
			for (xmlNodePtr ch = sroot ? sroot->children : NULL; ch != NULL; ch = ch->next)
			{
				if (ch->type != XML_ELEMENT_NODE || uofBaseName(ch) != "共享文本")
					continue;
				std::string item;
				bool has_child = false;
				for (xmlNodePtr sub = ch->children; sub != NULL; sub = sub->next)
				{
					if (sub->type == XML_ELEMENT_NODE)
					{
						has_child = true;
						std::string sbn = uofBaseName(sub);
						if (sbn == "文本串" || sbn == "文本")
							item += xmlNodeText(sub);
						else if (sbn == "句" || sbn == "文本句")
							impl->extractRunContent(sub, gmap, &zipfile, obj_map, mode, formatting, item, rendered_graphic_ids, seen_images, impl->m_encrypted);
						else
							impl->extractWordNode(sub, gmap, &zipfile, obj_map, mode, formatting, item, rendered_graphic_ids, seen_images, impl->m_encrypted);
					}
				}
				if (!has_child)
					item = xmlNodeText(ch);
				// Normalize legacy CR characters embedded in UOF shared strings
				for (size_t k = 0; k < item.size(); ++k)
				{
					if (item[k] == '\r')
						item[k] = ' ';
				}
				while (!item.empty() && (item[item.size() - 1] == '\n' || item[item.size() - 1] == ' '))
				{
					if (item[item.size() - 1] == '\n')
						item.erase(item.size() - 1);
					else
						break;
				}
				std::string ssid = uofAttr(ch, "标识符");
				if (!ssid.empty())
					shared_strings.by_id[ssid] = item;
				shared_strings.by_index.push_back(item);
			}
		}
		else if (ss_enc)
		{
			impl->m_encrypted = true;
		}

		// Parse main content.xml
		std::string content_xml;
		if (readZipEntryAuto(zipfile, "content.xml", impl->m_has_password, impl->m_password, content_xml, enc))
		{
			XmlDocGuard cdoc(parseXmlBuffer(content_xml, mode, impl->m_manage_xml_parser));
			xmlNodePtr croot = cdoc.doc ? xmlDocGetRootElement(cdoc.doc) : NULL;
			if (croot)
			{
				std::string cbn = uofBaseName(croot);
				std::string cns = xmlNsHref(croot);
				if (cbn == "文字处理文档" || cns.find("wordproc") != std::string::npos || doc_mimetype == "vnd.uof.text")
				{
					impl->extractWordChildren(croot, gmap, &zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, impl->m_encrypted);
				}
				else if (cbn == "电子表格文档" || cns.find("spreadsheet") != std::string::npos || doc_mimetype == "vnd.uof.spreadsheet")
				{
					for (xmlNodePtr ws = croot->children; ws != NULL; ws = ws->next)
					{
						if (ws->type != XML_ELEMENT_NODE)
							continue;
						std::string wsbn = uofBaseName(ws);
						if (wsbn == "工作表")
						{
							std::string sid = uofAttr(ws, "标识符");
							std::string fb = sheet_names.count(sid) ? sheet_names[sid] : "";
							impl->extractSpreadsheetWorksheet(
								ws, fb, shared_strings, gmap, &zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, impl->m_encrypted);
						}
						else if (wsbn == "工作表统计")
						{
							for (xmlNodePtr sm = ws->children; sm != NULL; sm = sm->next)
							{
								if (sm->type == XML_ELEMENT_NODE && uofBaseName(sm) == "工作表摘要")
								{
									std::string sname = uofAttr(sm, "名称");
									std::string spath = uofAttr(sm, "路径");
									if (!spath.empty() && !sname.empty())
									{
										std::string full_ws = resolveZipPath(spath, "content.xml");
										sheet_path_names[toAsciiLowerStr(full_ws)] = sname;
									}
								}
							}
						}
					}
				}
				else if (cbn == "演示文稿文档" || cns.find("presentation") != std::string::npos || doc_mimetype == "vnd.uof.presentation")
				{
					impl->extractPresentationDoc(croot, gmap, &zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, impl->m_encrypted);
				}
			}
		}
		else if (enc)
		{
			impl->m_encrypted = true;
			impl->m_error = true;
			zipfile.close();
			return "";
		}

		// UOF 3.0 per-sheet XML files: worksheets/sheet%d/content.xml
		for (size_t i = 0; i < sheet_files.size(); ++i)
		{
			std::string sxml;
			bool s_enc = false;
			if (!readZipEntryAuto(zipfile, sheet_files[i], impl->m_has_password, impl->m_password, sxml, s_enc))
			{
				if (s_enc)
					impl->m_encrypted = true;
				continue;
			}
			XmlDocGuard ws_doc(parseXmlBuffer(sxml, mode, impl->m_manage_xml_parser));
			xmlNodePtr ws_root = ws_doc.doc ? xmlDocGetRootElement(ws_doc.doc) : NULL;
			if (ws_root && uofBaseName(ws_root) == "工作表")
			{
				std::string sid = uofAttr(ws_root, "标识符");
				std::string lsf = toAsciiLowerStr(sheet_files[i]);
				std::string fb = sheet_path_names.count(lsf) ? sheet_path_names[lsf]
					: (sheet_names.count(sid) ? sheet_names[sid] : "");
				impl->extractSpreadsheetWorksheet(
					ws_root, fb, shared_strings, gmap, &zipfile, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, impl->m_encrypted);
			}
		}

		// Auxiliary: comments.xml
		std::string comments_xml;
		bool cm_enc = false;
		if (readZipEntryAuto(zipfile, "comments.xml", impl->m_has_password, impl->m_password, comments_xml, cm_enc))
		{
			XmlDocGuard cmdoc(parseXmlBuffer(comments_xml, mode, impl->m_manage_xml_parser));
			if (cmdoc.doc)
			{
				std::vector<UofCommentDef> comments;
				std::map<std::string, UofCommentDef> by_id;
				impl->collectComments(xmlDocGetRootElement(cmdoc.doc), gmap, &zipfile, obj_map, mode, formatting, comments, by_id, seen_images, impl->m_encrypted);
				for (size_t i = 0; i < comments.size(); ++i)
				{
					std::string author = user_names.count(comments[i].author) ? user_names[comments[i].author] : comments[i].author;
					out_text += impl->formatUofComment(author, comments[i].date, comments[i].text);
				}
			}
		}
		else if (cm_enc)
		{
			impl->m_encrypted = true;
		}

		// Auxiliary: hyperlinks.xml
		std::string links_xml;
		bool lk_enc = false;
		if (readZipEntryAuto(zipfile, "hyperlinks.xml", impl->m_has_password, impl->m_password, links_xml, lk_enc))
		{
			XmlDocGuard ldoc(parseXmlBuffer(links_xml, mode, impl->m_manage_xml_parser));
			if (ldoc.doc)
			{
				std::vector<UofHyperlinkDef> defs;
				std::map<std::string, UofHyperlinkDef> by_src;
				impl->collectHyperlinks(xmlDocGetRootElement(ldoc.doc), defs, by_src);
				for (size_t i = 0; i < defs.size(); ++i)
				{
					std::string disp = !defs[i].tip.empty() ? defs[i].tip : defs[i].target;
					impl->m_links.push_back(Link(defs[i].target, disp, 0));
					std::string formatted = formatUrl(defs[i].target, disp, formatting);
					if (!formatted.empty())
						appendParagraphBlock(out_text, formatted);
				}
			}
		}
		else if (lk_enc)
		{
			impl->m_encrypted = true;
		}

		// Auxiliary: non-internal user bookmarks (skip _GoBack etc.)
		std::string bm_xml;
		bool bm_enc = false;
		if (readZipEntryAuto(zipfile, "bookmarks.xml", impl->m_has_password, impl->m_password, bm_xml, bm_enc))
		{
			XmlDocGuard bdoc(parseXmlBuffer(bm_xml, mode, impl->m_manage_xml_parser));
			xmlNodePtr broot = bdoc.doc ? xmlDocGetRootElement(bdoc.doc) : NULL;
			for (xmlNodePtr ch = broot ? broot->children : NULL; ch != NULL; ch = ch->next)
			{
				if (ch->type == XML_ELEMENT_NODE && uofBaseName(ch) == "书签")
				{
					std::string bname = trimAscii(uofAttr(ch, "名称"));
					if (!bname.empty() && bname[0] != '_')
						appendParagraphBlock(out_text, bname);
				}
			}
		}
		else if (bm_enc)
		{
			impl->m_encrypted = true;
		}

		// Auxiliary: any unreferenced images under /data/ or remaining objectData payloads
		if (impl->m_image_callback && formatting.parse_document_images)
		{
			for (size_t i = 0; i < all_files.size(); ++i)
			{
				const std::string& fn = all_files[i];
				std::string lfn = toAsciiLowerStr(fn);
				if (lfn.compare(0, 5, "data/") == 0 && isImageExtOrType(lfn))
					impl->dispatchImageFromZipOrObject(fn, "", &zipfile, obj_map, formatting, out_text, seen_images, impl->m_encrypted);
			}
		}
		impl->dispatchRemainingObjects(&zipfile, obj_map, mode, formatting, out_text, seen_images, impl->m_encrypted);

		zipfile.close();
		if (impl->m_encrypted)
		{
			impl->m_error = true;
			return "";
		}
		return out_text;
	}

	// Flat XML UOF 1.0 / 1.1 path
	std::string xml;
	if (!impl->loadFlatXmlSource(xml))
	{
		impl->m_error = true;
		return "";
	}
	XmlDocGuard doc(parseXmlBuffer(xml, mode, impl->m_manage_xml_parser));
	if (!doc.doc)
	{
		impl->m_error = true;
		return "";
	}
	xmlNodePtr root = xmlDocGetRootElement(doc.doc);
	if (!root)
	{
		impl->m_error = true;
		return "";
	}

	UofGraphicMap gmap;
	std::map<std::string, UofObjectPayload> obj_map;
	std::vector<UofHyperlinkDef> link_defs;
	std::map<std::string, UofHyperlinkDef> link_by_src;
	std::vector<UofCommentDef> comments;
	std::map<std::string, UofCommentDef> comments_by_id;

	for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
	{
		if (ch->type != XML_ELEMENT_NODE)
			continue;
		std::string bn = uofBaseName(ch);
		if (bn == "对象集")
		{
			impl->collectGraphicsFromSubtree(ch, gmap);
			impl->collectObjects(ch, obj_map);
		}
		else if (bn == "链接集")
		{
			impl->collectHyperlinks(ch, link_defs, link_by_src);
		}
		else if (bn == "安全")
		{
			for (xmlNodePtr sc = ch->children; sc != NULL; sc = sc->next)
			{
				if (sc->type == XML_ELEMENT_NODE && uofBaseName(sc) == "加密")
				{
					impl->m_encrypted = true;
					impl->m_error = true;
					return "";
				}
			}
		}
	}

	bool flat_enc = false;
	UofSharedStrings empty_ss;
	for (xmlNodePtr ch = root->children; ch != NULL; ch = ch->next)
	{
		if (ch->type != XML_ELEMENT_NODE)
			continue;
		std::string bn = uofBaseName(ch);
		if (bn == "文字处理")
		{
			for (xmlNodePtr wch = ch->children; wch != NULL; wch = wch->next)
			{
				if (wch->type != XML_ELEMENT_NODE)
					continue;
				std::string wbn = uofBaseName(wch);
				if (wbn == "主体")
					impl->extractWordChildren(wch, gmap, NULL, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, flat_enc);
				else if (wbn == "批注集")
					impl->collectComments(wch, gmap, NULL, obj_map, mode, formatting, comments, comments_by_id, seen_images, flat_enc);
			}
		}
		else if (bn == "电子表格")
		{
			for (xmlNodePtr sch = ch->children; sch != NULL; sch = sch->next)
			{
				if (sch->type != XML_ELEMENT_NODE)
					continue;
				std::string sbn = uofBaseName(sch);
				if (sbn == "主体")
				{
					for (xmlNodePtr ws = sch->children; ws != NULL; ws = ws->next)
					{
						if (ws->type == XML_ELEMENT_NODE && uofBaseName(ws) == "工作表")
						{
							impl->extractSpreadsheetWorksheet(
								ws, "", empty_ss, gmap, NULL, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, flat_enc);
						}
					}
				}
				else if (sbn == "批注集")
				{
					impl->collectComments(sch, gmap, NULL, obj_map, mode, formatting, comments, comments_by_id, seen_images, flat_enc);
				}
			}
		}
		else if (bn == "演示文稿")
		{
			impl->extractPresentationDoc(ch, gmap, NULL, obj_map, mode, formatting, out_text, rendered_graphic_ids, seen_images, flat_enc);
			for (xmlNodePtr pch = ch->children; pch != NULL; pch = pch->next)
			{
				if (pch->type == XML_ELEMENT_NODE && uofBaseName(pch) == "批注集")
					impl->collectComments(pch, gmap, NULL, obj_map, mode, formatting, comments, comments_by_id, seen_images, flat_enc);
			}
		}
		else if (bn == "批注集")
		{
			impl->collectComments(ch, gmap, NULL, obj_map, mode, formatting, comments, comments_by_id, seen_images, flat_enc);
		}
	}

	for (size_t i = 0; i < comments.size(); ++i)
		out_text += impl->formatUofComment(comments[i].author, comments[i].date, comments[i].text);

	for (size_t i = 0; i < link_defs.size(); ++i)
	{
		std::string disp = !link_defs[i].tip.empty() ? link_defs[i].tip : link_defs[i].target;
		impl->m_links.push_back(Link(link_defs[i].target, disp, 0));
		std::string formatted = formatUrl(link_defs[i].target, disp, formatting);
		if (!formatted.empty())
			appendParagraphBlock(out_text, formatted);
	}

	// If any non-rendered base64 image or OLE object payloads remain in 对象集, dispatch them
	impl->dispatchRemainingObjects(NULL, obj_map, mode, formatting, out_text, seen_images, flat_enc);

	return out_text;
}

Metadata UOFParser::metaData()
{
	Metadata meta;
	impl->m_error = false;
	impl->m_encrypted = false;

	XmlDocGuard meta_doc;
	xmlNodePtr meta_root = NULL;

	if (impl->sourceHasZipMagic())
	{
		std::string decrypted_zip_backing;
		ScopedSecretString decrypted_zip_guard(decrypted_zip_backing);
		DocToTextUnzip zipfile;
		bool sec_enc = false;
		if (!impl->openResolvedUofZip(zipfile, decrypted_zip_backing, PARSE_XML, sec_enc))
		{
			impl->m_encrypted = sec_enc;
			impl->m_error = true;
			return meta;
		}
		std::string mxml;
		bool enc = false;
		if (!readZipEntryAuto(zipfile, "_meta/meta.xml", impl->m_has_password, impl->m_password, mxml, enc))
		{
			if (enc)
				impl->m_encrypted = true;
			impl->m_error = enc;
			zipfile.close();
			return meta;
		}
		zipfile.close();
		meta_doc.reset(parseXmlBuffer(mxml, PARSE_XML, impl->m_manage_xml_parser));
		meta_root = meta_doc.doc ? xmlDocGetRootElement(meta_doc.doc) : NULL;
	}
	else
	{
		std::string xml;
		if (!impl->loadFlatXmlSource(xml))
		{
			impl->m_error = true;
			return meta;
		}
		meta_doc.reset(parseXmlBuffer(xml, PARSE_XML, impl->m_manage_xml_parser));
		xmlNodePtr root = meta_doc.doc ? xmlDocGetRootElement(meta_doc.doc) : NULL;
		for (xmlNodePtr ch = root ? root->children : NULL; ch != NULL; ch = ch->next)
		{
			if (ch->type == XML_ELEMENT_NODE && uofBaseName(ch) == "元数据")
			{
				meta_root = ch;
				break;
			}
		}
	}

	if (!meta_root)
		return meta;

	std::string creator_fallback;
	for (xmlNodePtr ch = meta_root->children; ch != NULL; ch = ch->next)
	{
		if (ch->type != XML_ELEMENT_NODE)
			continue;
		std::string bn = uofBaseName(ch);
		std::string val = trimAscii(xmlNodeText(ch));
		if (val.empty() && bn != "关键字集" && bn != "用户自定义元数据集")
			continue;

		if (bn == "作者")
		{
			meta.setAuthorType(Metadata::EXTRACTED);
			meta.setAuthor(val);
		}
		else if (bn == "创建者")
		{
			creator_fallback = val;
		}
		else if (bn == "最后作者")
		{
			meta.setLastModifiedByType(Metadata::EXTRACTED);
			meta.setLastModifiedBy(val);
		}
		else if (bn == "创建日期")
		{
			tm d;
			if (parseFlexibleIsoDate(val, d))
			{
				meta.setCreationDateType(Metadata::EXTRACTED);
				meta.setCreationDate(d);
			}
		}
		else if (bn == "页数")
		{
			int pc = parseBoundedInt(val, 1, 1000000, 0);
			if (pc > 0)
			{
				meta.setPageCountType(Metadata::EXTRACTED);
				meta.setPageCount(pc);
			}
		}
		else if (bn == "字数")
		{
			int wc = parseBoundedInt(val, 1, 100000000, 0);
			if (wc > 0)
			{
				meta.setWordCountType(Metadata::EXTRACTED);
				meta.setWordCount(wc);
			}
		}
		else if (bn == "用户自定义元数据集")
		{
			for (xmlNodePtr ud = ch->children; ud != NULL; ud = ud->next)
			{
				if (ud->type == XML_ELEMENT_NODE && uofBaseName(ud) == "用户自定义元数据")
				{
					std::string k = uofAttr(ud, "名称");
					std::string v = trimAscii(xmlNodeText(ud));
					if (!k.empty() && !v.empty())
						meta.addField(k, Variant(v));
				}
			}
		}
		else if (bn == "标题" || bn == "主题" || bn == "摘要" || bn == "分类" ||
		         bn == "创建应用程序" || bn == "文档模板" || bn == "公司名称")
		{
			meta.addField(bn, Variant(val));
		}
	}

	if (meta.authorType() == Metadata::NONE && !creator_fallback.empty())
	{
		meta.setAuthorType(Metadata::EXTRACTED);
		meta.setAuthor(creator_fallback);
	}
	return meta;
}

bool UOFParser::error()
{
	return impl->m_error;
}

bool UOFParser::encrypted()
{
	return impl->m_encrypted;
}
