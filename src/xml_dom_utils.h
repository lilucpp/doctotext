#ifndef DOCTOTEXT_XML_DOM_UTILS_H
#define DOCTOTEXT_XML_DOM_UTILS_H

#include <libxml/parser.h>
#include <libxml/tree.h>
#include "doctotext_unzip.h"
#include "formatting_style.h"
#include "misc.h"
#include "xml_fixer.h"
#include "xml_stream.h"
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace doctotext
{
namespace xml_dom_utils
{
	static const size_t kMaxDocumentImageBytes = static_cast<size_t>(8) * 1024u * 1024u;

	struct XmlDocGuard
	{
		xmlDocPtr doc;
		explicit XmlDocGuard(xmlDocPtr d = NULL) : doc(d) {}
		~XmlDocGuard()
		{
			if (doc)
				xmlFreeDoc(doc);
		}
		XmlDocGuard(const XmlDocGuard&) = delete;
		XmlDocGuard& operator=(const XmlDocGuard&) = delete;
		void reset(xmlDocPtr d = NULL)
		{
			if (doc)
				xmlFreeDoc(doc);
			doc = d;
		}
	};

	inline xmlDocPtr parseXmlBuffer(const std::string& xml, XmlParseMode mode, bool manage_xml_parser, int extra_flags = 0)
	{
		if (xml.empty())
			return NULL;
		XmlStream::ensureXmlParserInitialized(manage_xml_parser);
		int base_flags = XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING | extra_flags;
		if (mode != PARSE_XML)
			base_flags |= XML_PARSE_RECOVER;
		std::string fixed;
		const std::string* src = &xml;
		if (mode == FIX_XML)
		{
			DocToTextXmlFixer fixer;
			fixed = fixer.fix(xml);
			src = &fixed;
		}
		if (src->size() > static_cast<size_t>(INT_MAX))
			return NULL;
		xmlDocPtr doc = xmlReadMemory(src->data(), static_cast<int>(src->size()), NULL, NULL, base_flags);
		if (!doc && mode == PARSE_XML)
		{
			doc = xmlReadMemory(src->data(), static_cast<int>(src->size()), NULL, NULL, base_flags | XML_PARSE_RECOVER);
		}
		return doc;
	}

	inline std::string xmlLocalName(xmlNodePtr node)
	{
		if (!node || !node->name)
			return "";
		return reinterpret_cast<const char*>(node->name);
	}

	inline std::string xmlNsHref(xmlNodePtr node)
	{
		if (!node || !node->ns || !node->ns->href)
			return "";
		return reinterpret_cast<const char*>(node->ns->href);
	}

	inline std::string xmlAttrValue(xmlNodePtr node, const char* local_name)
	{
		if (!node || !local_name)
			return "";
		for (xmlAttrPtr prop = node->properties; prop != NULL; prop = prop->next)
		{
			if (prop->name && std::strcmp(reinterpret_cast<const char*>(prop->name), local_name) == 0)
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

	inline std::string xmlNodeText(xmlNodePtr node)
	{
		if (!node)
			return "";
		xmlChar* content = xmlNodeGetContent(node);
		if (!content)
			return "";
		std::string res(reinterpret_cast<const char*>(content));
		xmlFree(content);
		return res;
	}

	inline std::string trimAscii(const std::string& s)
	{
		size_t start = 0;
		while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
			++start;
		size_t end = s.size();
		while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
			--end;
		return s.substr(start, end - start);
	}

	inline bool hasZipMagic(const unsigned char* data, size_t size)
	{
		if (!data || size < 4)
			return false;
		return data[0] == 0x50 && data[1] == 0x4B &&
		       ((data[2] == 0x03 && data[3] == 0x04) ||
		        (data[2] == 0x05 && data[3] == 0x06) ||
		        (data[2] == 0x07 && data[3] == 0x08));
	}

	inline bool readFilePrefix(const std::string& file_name, std::string& out, size_t max_bytes)
	{
		std::ifstream fs(file_name.c_str(), std::ios::binary);
		if (!fs.is_open())
			return false;
		out.resize(max_bytes);
		fs.read(&out[0], static_cast<std::streamsize>(max_bytes));
		out.resize(static_cast<size_t>(fs.gcount()));
		return true;
	}

	inline bool readWholeFile(const std::string& file_name, std::string& out)
	{
		std::ifstream fs(file_name.c_str(), std::ios::binary);
		if (!fs.is_open())
			return false;
		out.assign((std::istreambuf_iterator<char>(fs)), std::istreambuf_iterator<char>());
		return true;
	}

	inline std::string dirOfZipPath(const std::string& path)
	{
		size_t pos = path.find_last_of('/');
		if (pos == std::string::npos)
			return "";
		return path.substr(0, pos + 1);
	}

	inline std::string resolveZipPath(const std::string& base_dir, const std::string& target)
	{
		if (target.empty())
			return "";
		if (target[0] == '/' || target[0] == '\\')
			return normalizeZipPath(target.substr(1));
		if (base_dir.empty() || base_dir[base_dir.size() - 1] == '/')
			return normalizeZipPath(base_dir + target);
		return normalizeZipPath(base_dir + "/" + target);
	}

	inline bool findZipEntryCaseInsensitive(DocToTextUnzip& unzip, const std::string& wanted, std::string& out_actual)
	{
		if (unzip.exists(wanted))
		{
			out_actual = wanted;
			return true;
		}
		std::string norm_wanted = normalizeZipPath(wanted);
		if (!norm_wanted.empty() && norm_wanted != wanted && unzip.exists(norm_wanted))
		{
			out_actual = norm_wanted;
			return true;
		}
		std::vector<std::string> files;
		if (!unzip.getFileList(files))
			return false;
		for (size_t i = 0; i < files.size(); ++i)
		{
			if (asciiEqualsIgnoreCase(files[i], norm_wanted.c_str()))
			{
				out_actual = files[i];
				return true;
			}
		}
		return false;
	}

	inline bool readZipEntryBounded(DocToTextUnzip& unzip,
	                                const std::string& entry_name,
	                                bool has_password,
	                                const std::string& password,
	                                size_t max_bytes,
	                                std::string& out_contents,
	                                bool& out_encrypted)
	{
		out_encrypted = false;
		out_contents.clear();
		std::string actual;
		if (!findZipEntryCaseInsensitive(unzip, entry_name, actual))
			return false;
		if (max_bytes > 0)
		{
			unsigned long declared_sz = 0;
			if (unzip.getFileSize(actual, declared_sz) && static_cast<size_t>(declared_sz) > max_bytes)
				return false;
		}
		int limit = (max_bytes > 0 && max_bytes < static_cast<size_t>(INT_MAX)) ? static_cast<int>(max_bytes + 1u) : 0;
		bool ok = false;
		if (!unzip.isEncryptedEntry(actual))
			ok = unzip.read(actual, &out_contents, limit);
		else if (has_password)
		{
			ok = unzip.readWithPassword(actual, &out_contents, password.c_str(), limit);
			if (!ok)
				out_encrypted = true;
		}
		else
		{
			ok = unzip.readWithPassword(actual, &out_contents, "", limit);
			if (!ok)
				out_encrypted = true;
		}
		if (!ok)
		{
			out_contents.clear();
			return false;
		}
		if (max_bytes > 0 && out_contents.size() > max_bytes)
		{
			out_contents.clear();
			return false;
		}
		return true;
	}

	inline bool readZipEntryAuto(DocToTextUnzip& unzip,
	                             const std::string& entry_name,
	                             bool has_password,
	                             const std::string& password,
	                             std::string& out_contents,
	                             bool& out_encrypted,
	                             int num_of_chars = 0)
	{
		out_encrypted = false;
		std::string actual;
		if (!findZipEntryCaseInsensitive(unzip, entry_name, actual))
			return false;
		if (!unzip.isEncryptedEntry(actual))
			return unzip.read(actual, &out_contents, num_of_chars);
		if (has_password)
		{
			if (unzip.readWithPassword(actual, &out_contents, password.c_str(), num_of_chars))
				return true;
			out_encrypted = true;
			return false;
		}
		if (unzip.readWithPassword(actual, &out_contents, "", num_of_chars))
			return true;
		out_encrypted = true;
		return false;
	}

	inline bool parseFlexibleIsoDate(const std::string& raw, tm& out_tm)
	{
		std::string s = trimAscii(raw);
		if (s.empty())
			return false;
		std::memset(&out_tm, 0, sizeof(out_tm));
		int y = 0, m = 1, d = 1, hh = 0, mm = 0, ss = 0;
		char sep = 0;
		if (std::sscanf(s.c_str(), "%d-%d-%d%c%d:%d:%d", &y, &m, &d, &sep, &hh, &mm, &ss) >= 3 && y >= 1900)
		{
			out_tm.tm_year = y - 1900;
			out_tm.tm_mon = (m >= 1 && m <= 12) ? (m - 1) : 0;
			out_tm.tm_mday = (d >= 1 && d <= 31) ? d : 1;
			out_tm.tm_hour = hh;
			out_tm.tm_min = mm;
			out_tm.tm_sec = ss;
			return true;
		}
		return string_to_date(s, out_tm);
	}

	inline void appendParagraphBlock(std::string& dst, const std::string& block)
	{
		if (block.empty())
			return;
		if (!dst.empty() && dst[dst.size() - 1] != '\n')
			dst += '\n';
		dst += block;
		if (dst[dst.size() - 1] != '\n')
			dst += '\n';
	}

	inline bool base64Decode(const std::string& src, std::vector<unsigned char>& out)
	{
		static const int kDec[256] = {
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
			52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
			-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
			15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
			-1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
			41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
			-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
		};
		out.clear();
		unsigned int val = 0;
		int valb = -8;
		for (size_t i = 0; i < src.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(src[i]);
			if (std::isspace(c))
				continue;
			if (c == '=')
			{
				// Reset bit accumulator so concatenated chunked Base64 streams (e.g. UOF 1.1) realign cleanly
				val = 0;
				valb = -8;
				continue;
			}
			int d = kDec[c];
			if (d == -1)
				return false;
			val = (val << 6) + static_cast<unsigned int>(d);
			valb += 6;
			if (valb >= 0)
			{
				out.push_back(static_cast<unsigned char>((val >> valb) & 0xFF));
				valb -= 8;
			}
		}
		return true;
	}
} // namespace xml_dom_utils
} // namespace doctotext

#endif
