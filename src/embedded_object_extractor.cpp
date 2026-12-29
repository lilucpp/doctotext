#include "embedded_object_extractor.h"

#include "charsetdetect.h"
#include "doc_parser.h"
#include "doctotext_unzip.h"
#include "misc.h"
#include "poppler_decrypt.h"
#include "ppt_parser.h"
#include "thread_safe_ole_storage.h"
#include "thread_safe_ole_stream_reader.h"
#include "xls_parser.h"
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <wv2/textconverter.h>
#include <zlib.h>

namespace doctotext
{
namespace
{
	EmbeddedExtractionContext*& tlsContextSlot()
	{
		static thread_local EmbeddedExtractionContext* s_active = NULL;
		return s_active;
	}

	uint16_t readU16LE(const unsigned char* p)
	{
		return static_cast<uint16_t>(p[0]) |
		       (static_cast<uint16_t>(p[1]) << 8);
	}

	uint32_t readU32LE(const unsigned char* p)
	{
		return (uint32_t)p[0] |
		       ((uint32_t)p[1] << 8) |
		       ((uint32_t)p[2] << 16) |
		       ((uint32_t)p[3] << 24);
	}

	std::string baseFileName(const std::string& path)
	{
		size_t pos = path.find_last_of("\\/");
		if (pos == std::string::npos)
			return path;
		return path.substr(pos + 1);
	}

	std::string sanitizeStreamName(const std::string& name)
	{
		std::string out;
		out.reserve(name.size());
		for (size_t i = 0; i < name.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(name[i]);
			if (c >= 0x20u)
				out.push_back(static_cast<char>(c));
		}
		return out;
	}

	std::string joinSourcePath(const std::string& base, const std::string& leaf)
	{
		std::string clean_leaf = sanitizeStreamName(leaf);
		if (base.empty())
			return clean_leaf;
		if (clean_leaf.empty())
			return base;
		return base + "/" + clean_leaf;
	}

	bool isValidUtf8Str(const std::string& s)
	{
		const size_t n = s.size();
		for (size_t i = 0; i < n; )
		{
			unsigned char b0 = static_cast<unsigned char>(s[i]);
			if (b0 <= 0x7Fu)
			{
				++i;
			}
			else if ((b0 & 0xE0u) == 0xC0u)
			{
				if (b0 < 0xC2u || i + 1 >= n)
					return false;
				unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
				if ((b1 & 0xC0u) != 0x80u)
					return false;
				i += 2;
			}
			else if ((b0 & 0xF0u) == 0xE0u)
			{
				if (i + 2 >= n)
					return false;
				unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
				unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
				if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u)
					return false;
				if (b0 == 0xE0u && b1 < 0xA0u)
					return false;
				if (b0 == 0xEDu && b1 >= 0xA0u)
					return false;
				i += 3;
			}
			else if ((b0 & 0xF8u) == 0xF0u)
			{
				if (b0 > 0xF4u || i + 3 >= n)
					return false;
				unsigned char b1 = static_cast<unsigned char>(s[i + 1]);
				unsigned char b2 = static_cast<unsigned char>(s[i + 2]);
				unsigned char b3 = static_cast<unsigned char>(s[i + 3]);
				if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u)
					return false;
				if (b0 == 0xF0u && b1 < 0x90u)
					return false;
				if (b0 == 0xF4u && b1 > 0x8Fu)
					return false;
				i += 4;
			}
			else
			{
				return false;
			}
		}
		return true;
	}

	bool tryConvertCodepageToUtf8(const std::string& raw, const char* charset, std::string& out_utf8)
	{
		if (!charset || !*charset)
			return false;
		wvWare::TextConverter tc(charset);
		if (!tc.isOk())
			return false;
		wvWare::UString ustr = tc.convert(raw);
		std::string utf8 = ustring_to_string(ustr);
		if (utf8.empty() || !isValidUtf8Str(utf8))
			return false;
		out_utf8 = utf8;
		return true;
	}

	bool looksLikeGbkHighPairs(const std::string& raw)
	{
		const size_t n = raw.size();
		bool has_pair = false;
		for (size_t i = 0; i < n; )
		{
			unsigned char b0 = static_cast<unsigned char>(raw[i]);
			if (b0 <= 0x7Fu)
			{
				++i;
			}
			else if (b0 >= 0x81u && b0 <= 0xFEu && i + 1 < n)
			{
				unsigned char b1 = static_cast<unsigned char>(raw[i + 1]);
				if (b1 < 0x80u || b1 > 0xFEu)
					return false;
				has_pair = true;
				i += 2;
			}
			else
			{
				return false;
			}
		}
		return has_pair;
	}

	std::string normalizeToUtf8(const std::string& raw)
	{
		if (raw.empty() || isValidUtf8Str(raw))
			return raw;

		std::string detected_charset;
		if (raw.size() >= 32)
		{
			csd_t csd = csd_open();
			if (csd != reinterpret_cast<csd_t>(-1))
			{
				csd_consider(csd, raw.data(), static_cast<int>(raw.size()));
				const char* cs = csd_close(csd);
				if (cs != NULL)
					detected_charset = cs;
			}
		}

		std::string utf8;
		if (looksLikeGbkHighPairs(raw) && tryConvertCodepageToUtf8(raw, "GB18030", utf8))
			return utf8;
		if (!detected_charset.empty() &&
		    tryConvertCodepageToUtf8(raw, detected_charset.c_str(), utf8))
			return utf8;
		if (tryConvertCodepageToUtf8(raw, "CP1252", utf8))
			return utf8;
		if (tryConvertCodepageToUtf8(raw, "GB18030", utf8))
			return utf8;
		return raw;
	}

	std::string computeSha256Hex(const unsigned char* data, size_t size)
	{
		unsigned char dig[32];
		static const unsigned char kEmpty = 0;
		poppler_sha256((data && size > 0) ? data : &kEmpty, size, dig);
		static const char kHex[] = "0123456789abcdef";
		std::string out(64, '0');
		for (size_t i = 0; i < 32; ++i)
		{
			out[i * 2] = kHex[(dig[i] >> 4) & 0x0Fu];
			out[i * 2 + 1] = kHex[dig[i] & 0x0Fu];
		}
		return out;
	}

	bool canRecordAttachment(const EmbeddedExtractionContext& ctx)
	{
		return ctx.formatting.collect_embedded_attachments != EMBEDDED_ATTACHMENTS_OFF &&
		       ctx.attachments != NULL &&
		       ctx.attachments->size() < kMaxCollectedAttachments;
	}

	size_t appendAttachmentRecord(EmbeddedExtractionContext& ctx,
	                              const std::string& file_name,
	                              const unsigned char* data,
	                              size_t size,
	                              const std::string& category,
	                              bool parsed_as_text,
	                              bool encrypted)
	{
		std::string clean_name = normalizeToUtf8(file_name);
		if (clean_name.empty())
			clean_name = !ctx.source_path.empty() ? baseFileName(ctx.source_path) : "embedded_object";
		Attachment att(clean_name);
		if (data != NULL && size > 0)
			att.setBinaryContent(std::string(reinterpret_cast<const char*>(data), size));
		enrichAttachmentMetadata(
			att, data, size, category, ctx.source_path, ctx.original_path,
			static_cast<size_t>(ctx.depth), parsed_as_text, encrypted);
		ctx.attachments->push_back(att);
		return ctx.attachments->size() - 1;
	}

	void appendExtractedBlock(std::string& dst, const std::string& block)
	{
		if (block.empty())
			return;
		bool has_non_ws = false;
		for (size_t i = 0; i < block.size(); ++i)
		{
			unsigned char c = (unsigned char)block[i];
			if (c != ' ' && c != '\t' && c != '\r' && c != '\n')
			{
				has_non_ws = true;
				break;
			}
		}
		if (!has_non_ws)
			return;
		if (!dst.empty() && dst[dst.size() - 1] != '\n')
			dst += '\n';
		dst += block;
		if (dst[dst.size() - 1] != '\n')
			dst += '\n';
	}

	struct ScopedContextPassword
	{
		EmbeddedExtractionContext& ctx;
		bool prev_has_password;
		std::string prev_password;

		ScopedContextPassword(EmbeddedExtractionContext& c, bool has_pw, const std::string& pw)
			: ctx(c), prev_has_password(c.has_password), prev_password(c.password)
		{
			ctx.has_password = has_pw;
			ctx.password = pw;
		}
		~ScopedContextPassword()
		{
			ctx.has_password = prev_has_password;
			ctx.password = prev_password;
		}
		ScopedContextPassword(const ScopedContextPassword&) = delete;
		ScopedContextPassword& operator=(const ScopedContextPassword&) = delete;
	};

	template <typename AttemptFn>
	bool retryWithPasswordCandidates(EmbeddedExtractionContext& ctx,
	                                 const std::string& hint_name,
	                                 AttemptFn attempt_fn)
	{
		const bool outer_has_pw = ctx.has_password;
		const std::string outer_pw = ctx.password;

		if (outer_has_pw)
		{
			ScopedContextPassword pw_guard(ctx, true, outer_pw);
			if (attempt_fn(outer_pw))
				return true;
		}
		if (!ctx.password_callback)
			return false;

		static const int kMaxPasswordCandidates = 10000;
		const char* hint = hint_name.empty() ? "embedded" : hint_name.c_str();
		for (int i = 0; i < kMaxPasswordCandidates; ++i)
		{
			const char* cand = ctx.password_callback(hint, i, ctx.password_user_data);
			if (cand == NULL)
				break;
			std::string cand_str(cand);
			if (outer_has_pw && cand_str == outer_pw)
				continue;
			ScopedContextPassword pw_guard(ctx, true, cand_str);
			if (attempt_fn(cand_str))
				return true;
		}
		return false;
	}

	bool findActualStreamIgnoreCase(ThreadSafeOLEStorage& storage,
	                                const std::vector<std::string>& entries,
	                                const char* target,
	                                std::string& out_actual_name)
	{
		for (size_t i = 0; i < entries.size(); ++i)
		{
			if (asciiEqualsIgnoreCase(entries[i], target))
			{
				AbstractOLEStreamReader* r = storage.createStreamReader(entries[i]);
				if (r != NULL)
				{
					delete r;
					out_actual_name = entries[i];
					return true;
				}
			}
		}
		return false;
	}

	bool hasActualStreamIgnoreCase(ThreadSafeOLEStorage& storage,
	                               const std::vector<std::string>& entries,
	                               const char* target)
	{
		std::string unused_name;
		return findActualStreamIgnoreCase(storage, entries, target, unused_name);
	}

	bool findDirectPayloadStreamName(ThreadSafeOLEStorage& storage,
	                                 const std::vector<std::string>& entries,
	                                 std::string& out_actual_name)
	{
		static const char* const kDirectStreamNames[] = {"CONTENTS", "Package", "EmbeddedOdf"};
		for (size_t i = 0; i < sizeof(kDirectStreamNames) / sizeof(kDirectStreamNames[0]); ++i)
		{
			if (findActualStreamIgnoreCase(storage, entries, kDirectStreamNames[i], out_actual_name))
				return true;
		}
		return false;
	}

	bool inflateZlibBounded(const unsigned char* src,
	                        size_t src_len,
	                        size_t max_out_bytes,
	                        std::vector<unsigned char>& out)
	{
		out.clear();
		if (!src || src_len < 2 || max_out_bytes == 0 || src_len > max_out_bytes ||
		    src_len > static_cast<size_t>(UINT_MAX))
			return false;

		struct ZStreamGuard
		{
			z_stream zs;
			bool inited;
			ZStreamGuard() : inited(false) { std::memset(&zs, 0, sizeof(zs)); }
			~ZStreamGuard()
			{
				if (inited)
					inflateEnd(&zs);
			}
		} guard;

		if (inflateInit(&guard.zs) != Z_OK)
			return false;
		guard.inited = true;

		guard.zs.next_in = reinterpret_cast<Bytef*>(const_cast<unsigned char*>(src));
		guard.zs.avail_in = static_cast<uInt>(src_len);

		unsigned char chunk[65536];
		while (true)
		{
			guard.zs.next_out = chunk;
			guard.zs.avail_out = sizeof(chunk);
			int rc = inflate(&guard.zs, Z_NO_FLUSH);
			size_t have = sizeof(chunk) - guard.zs.avail_out;
			if (have > 0)
			{
				if (have > max_out_bytes - out.size())
				{
					out.clear();
					return false;
				}
				out.insert(out.end(), chunk, chunk + have);
			}
			if (rc == Z_STREAM_END)
				return !out.empty();
			if (rc != Z_OK)
			{
				out.clear();
				return false;
			}
		}
	}

	bool extractFromMsoOLEStorage(ThreadSafeOLEStorage& storage,
	                              const std::string& hint_name,
	                              EmbeddedExtractionContext& ctx,
	                              std::string& out_text)
	{
		if (!ctx.formatting.parse_embedded_files || !storage.isValid())
			return false;
		if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
			return false;

		EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
		EmbeddedExtractionContext::ScopedDepth depth_guard(tls_scope.context());
		EmbeddedExtractionContext& active_ctx = tls_scope.context();
		++active_ctx.extracted_count;

		std::vector<std::string> entries;
		if (!storage.getStreamsAndStoragesList(entries) || entries.empty())
			return false;
		std::sort(entries.begin(), entries.end());

		bool any_extracted = false;
		size_t attempts = 0;
		const size_t max_attempts = static_cast<size_t>(active_ctx.max_count) * 4u;
		for (size_t i = 0; i < entries.size(); ++i)
		{
			if (active_ctx.extracted_count >= active_ctx.max_count || attempts >= max_attempts)
				break;
			const std::string& name = entries[i];
			if (name.empty() || static_cast<unsigned char>(name[0]) < 0x20u)
				continue;

			std::vector<unsigned char> raw;
			if (!readOLEStreamBytes(storage, name, active_ctx.max_bytes, raw) || raw.empty())
				continue;

			++attempts;
			const std::string item_hint = hint_name.empty() ? name : (hint_name + "/" + name);
			std::string sub_text;
			if (raw.size() >= 16 && std::memcmp(raw.data(), "ActiveMime", 10) == 0)
			{
				if (extractFromMsoBuffer(raw.data(), raw.size(), item_hint, active_ctx, sub_text))
				{
					appendExtractedBlock(out_text, sub_text);
					any_extracted = true;
				}
				continue;
			}

			std::vector<unsigned char> decoded;
			const unsigned char* payload_ptr = NULL;
			size_t payload_len = 0;
			if (raw.size() >= 6 && looksLikeZlibHeader(raw.data() + 4, raw.size() - 4))
			{
				uint32_t expected_len = readU32LE(raw.data());
				if (expected_len > 0 && expected_len <= active_ctx.max_bytes &&
				    inflateZlibBounded(raw.data() + 4, raw.size() - 4, active_ctx.max_bytes, decoded))
				{
					payload_ptr = decoded.data();
					payload_len = decoded.size();
				}
			}
			if (payload_ptr == NULL && looksLikeZlibHeader(raw.data(), raw.size()) &&
			    inflateZlibBounded(raw.data(), raw.size(), active_ctx.max_bytes, decoded))
			{
				payload_ptr = decoded.data();
				payload_len = decoded.size();
			}
			if (payload_ptr == NULL &&
			    ((raw.size() >= 8 && std::memcmp(raw.data(), "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0) ||
			     (raw.size() >= 5 && std::memcmp(raw.data(), "%PDF-", 5) == 0) ||
			     (raw.size() >= 4 && std::memcmp(raw.data(), "PK\x03\x04", 4) == 0) ||
			     (raw.size() >= 5 && std::memcmp(raw.data(), "{\\rtf", 5) == 0)))
			{
				payload_ptr = raw.data();
				payload_len = raw.size();
			}

			if (payload_ptr != NULL && payload_len > 0 &&
			    extractFromEmbeddedContainerBuffer(payload_ptr, payload_len, item_hint, active_ctx, sub_text))
			{
				appendExtractedBlock(out_text, sub_text);
				any_extracted = true;
			}
		}
		return any_extracted;
	}

	bool readCStr(const unsigned char* data, size_t size, size_t& pos, std::string& out_str)
	{
		if (pos >= size)
			return false;
		const void* nul = std::memchr(data + pos, '\0', size - pos);
		if (!nul)
			return false;
		size_t end = (const unsigned char*)nul - data;
		out_str.assign((const char*)(data + pos), end - pos);
		pos = end + 1;
		return true;
	}
}

EmbeddedExtractionContext* EmbeddedExtractionContext::current()
{
	return tlsContextSlot();
}

EmbeddedExtractionContext::ScopedContext::ScopedContext(EmbeddedExtractionContext& root_ctx, bool force_install)
	: m_prev(tlsContextSlot()), m_active(NULL), m_installed(false)
{
	if (m_prev != NULL && !force_install)
	{
		m_active = m_prev;
	}
	else
	{
		tlsContextSlot() = &root_ctx;
		m_active = &root_ctx;
		m_installed = true;
	}
}

EmbeddedExtractionContext::ScopedContext::~ScopedContext()
{
	if (m_installed)
		tlsContextSlot() = m_prev;
}

namespace
{
	bool detectRawOle10NativeName(const unsigned char* raw, size_t len, std::string& out_name)
	{
		if (!raw || len < 4)
			return false;
		if (len >= 14 && raw[0] == 'B' && raw[1] == 'M')
		{
			out_name = "ole_pbrush.bmp";
			return true;
		}
		if (len >= 8 && std::memcmp(raw, "\x89PNG\r\n\x1A\n", 8) == 0)
		{
			out_name = "ole_native.png";
			return true;
		}
		if (len >= 3 && raw[0] == 0xFF && raw[1] == 0xD8 && raw[2] == 0xFF)
		{
			out_name = "ole_native.jpg";
			return true;
		}
		if (len >= 6 && (std::memcmp(raw, "GIF87a", 6) == 0 || std::memcmp(raw, "GIF89a", 6) == 0))
		{
			out_name = "ole_native.gif";
			return true;
		}
		if (len >= 4 && (std::memcmp(raw, "II*\0", 4) == 0 || std::memcmp(raw, "MM\0*", 4) == 0))
		{
			out_name = "ole_native.tif";
			return true;
		}
		if (len >= 12 && std::memcmp(raw, "RIFF", 4) == 0 && std::memcmp(raw + 8, "WEBP", 4) == 0)
		{
			out_name = "ole_native.webp";
			return true;
		}
		if (len >= 5 && std::memcmp(raw, "%PDF-", 5) == 0)
		{
			out_name = "ole_native.pdf";
			return true;
		}
		if (len >= 5 && std::memcmp(raw, "{\\rtf", 5) == 0)
		{
			out_name = "ole_native.rtf";
			return true;
		}
		if ((len >= 4 && std::memcmp(raw, "PK\x03\x04", 4) == 0) ||
		    (len >= 8 && std::memcmp(raw, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0))
		{
			out_name.clear();
			return true;
		}
		return false;
	}

	bool parseOle10NativePackage(const unsigned char* data,
	                             size_t size,
	                             size_t max_bytes,
	                             std::string& out_name,
	                             std::vector<unsigned char>& out_payload,
	                             std::string* out_original_path = NULL)
	{
		// Minimum Ole10Native Package layout: 4B totalSize + 2B flags1(0x0002) + 2 NUL strings + 4B flags2/unknown + 4B cmdLen + 4B dataSize
		if (size < 20 || readU16LE(data + 4) != 0x0002u)
			return false;

		size_t pos = 6; // skip 4B total_size + 2B flags1
		std::string label;
		std::string file_path;
		if (!readCStr(data, size, pos, label))
			return false;
		if (!readCStr(data, size, pos, file_path))
			return false;

		// 2B flags2 + 2B unknown1 + 4B command_len
		if (pos + 8 > size)
			return false;
		pos += 4;
		uint32_t cmd_len = readU32LE(data + pos);
		pos += 4;
		if (cmd_len > size - pos)
			return false;
		pos += cmd_len;

		if (pos + 4 > size)
			return false;
		uint32_t data_size = readU32LE(data + pos);
		pos += 4;
		if (data_size == 0 || data_size > max_bytes || data_size > size - pos)
			return false;

		out_payload.assign(data + pos, data + pos + data_size);
		std::string utf8_label = normalizeToUtf8(label);
		std::string utf8_path = normalizeToUtf8(file_path);
		std::string clean_label = baseFileName(utf8_label);
		std::string clean_path = baseFileName(utf8_path);
		out_name = !clean_label.empty() ? clean_label : clean_path;
		if (out_original_path)
			*out_original_path = !utf8_path.empty() ? utf8_path : utf8_label;
		return true;
	}

	bool parseOle10NativeWithOrigin(const unsigned char* data,
	                                size_t size,
	                                size_t max_bytes,
	                                std::string& out_name,
	                                std::vector<unsigned char>& out_payload,
	                                std::string* out_original_path)
	{
		out_name.clear();
		out_payload.clear();
		if (out_original_path)
			out_original_path->clear();
		if (!data || size < 8 || size > max_bytes)
			return false;

		uint32_t total_size = readU32LE(data);
		if (total_size == 0 || total_size > max_bytes)
			return false;

		if (total_size >= 12 && parseOle10NativePackage(data, size, max_bytes, out_name, out_payload, out_original_path))
			return true;

		// Direct OLE1 server payload layout (e.g. PBrush BMP: 4B native_data_size + raw BM... bytes).
		if (total_size <= size - 4)
		{
			const unsigned char* raw = data + 4;
			std::string raw_name;
			if (detectRawOle10NativeName(raw, total_size, raw_name))
			{
				out_payload.assign(raw, raw + total_size);
				out_name = raw_name;
				return true;
			}
		}
		return false;
	}
}

void enrichAttachmentMetadata(Attachment& att,
                              const unsigned char* data,
                              size_t size,
                              const std::string& category,
                              const std::string& source_path,
                              const std::string& original_path,
                              size_t depth,
                              bool parsed_as_text,
                              bool encrypted)
{
	if (!att.hasField("size"))
		att.addField("size", Variant(size));
	if (!att.hasField("sha256"))
		att.addField("sha256", Variant(computeSha256Hex(data, size)));
	if (!category.empty() && !att.hasField("category"))
		att.addField("category", Variant(category));
	if (!source_path.empty() && !att.hasField("source_path"))
		att.addField("source_path", Variant(source_path));
	if (!original_path.empty() && !att.hasField("original_path"))
		att.addField("original_path", Variant(original_path));
	if (!att.hasField("depth"))
		att.addField("depth", Variant(depth));
	att.addField("parsed_as_text", Variant(std::string(parsed_as_text ? "1" : "0")));
	att.addField("encrypted", Variant(std::string(encrypted ? "1" : "0")));
}

bool isTextLikeBuffer(const unsigned char* data, size_t size)
{
	if (!data || size == 0)
		return false;
	if (size >= 2 &&
	    ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF)))
		return true;
	size_t sample_len = std::min(size, (size_t)4096);
	size_t control_count = 0;
	for (size_t i = 0; i < sample_len; ++i)
	{
		unsigned char c = data[i];
		if (c == 0)
			return false;
		if (c < 0x20 && c != '\t' && c != '\r' && c != '\n' && c != '\f')
			++control_count;
	}
	return control_count * 20 <= sample_len;
}

bool parseOle10Native(const unsigned char* data,
                      size_t size,
                      size_t max_bytes,
                      std::string& out_name,
                      std::vector<unsigned char>& out_payload)
{
	return parseOle10NativeWithOrigin(data, size, max_bytes, out_name, out_payload, NULL);
}

bool looksLikeZlibHeader(const unsigned char* p, size_t len)
{
	if (!p || len < 2)
		return false;
	if ((p[0] & 0x0Fu) != 0x08u || (p[0] >> 4u) > 7u)
		return false;
	unsigned int hdr = (static_cast<unsigned int>(p[0]) << 8u) | static_cast<unsigned int>(p[1]);
	return (hdr % 31u) == 0u;
}

bool readOLEStreamBytes(ThreadSafeOLEStorage& storage,
                        const std::string& stream_name,
                        size_t max_bytes,
                        std::vector<unsigned char>& out_bytes)
{
	out_bytes.clear();
	AbstractOLEStreamReader* reader = storage.createStreamReader(stream_name);
	if (!reader)
		return false;
	size_t sz = reader->size();
	if (sz == 0 || sz > max_bytes)
	{
		delete reader;
		return false;
	}
	try
	{
		out_bytes.resize(sz);
		bool ok = reader->read(out_bytes.data(), sz);
		delete reader;
		if (!ok)
		{
			out_bytes.clear();
			return false;
		}
		return true;
	}
	catch (...)
	{
		delete reader;
		out_bytes.clear();
		return false;
	}
}

bool extractFromEmbeddedBuffer(const unsigned char* data,
                               size_t size,
                               const std::string& hint_name,
                               EmbeddedExtractionContext& ctx,
                               std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files)
		return false;
	if (!data || size == 0)
		return false;
	if (size > ctx.max_bytes)
	{
		if (ctx.verbose_logging && ctx.log_stream)
			*ctx.log_stream << "Skipping embedded object (" << hint_name << "): exceeds max_bytes limit.\n";
		return false;
	}
	if (ctx.depth >= ctx.max_depth)
	{
		if (ctx.verbose_logging && ctx.log_stream)
			*ctx.log_stream << "Skipping embedded object (" << hint_name << "): max recursion depth reached.\n";
		return false;
	}
	if (ctx.extracted_count >= ctx.max_count)
	{
		if (ctx.verbose_logging && ctx.log_stream)
			*ctx.log_stream << "Skipping embedded object (" << hint_name << "): max embedded count reached.\n";
		return false;
	}

	EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
	EmbeddedExtractionContext& active_ctx = tls_scope.context();
	const bool suppress_self = active_ctx.suppress_top_attachment;
	active_ctx.suppress_top_attachment = false;
	const std::string fallback_src = active_ctx.source_path.empty() ? sanitizeStreamName(hint_name) : active_ctx.source_path;
	EmbeddedExtractionContext::ScopedSourceMeta src_guard(active_ctx, fallback_src, active_ctx.original_path);
	EmbeddedExtractionContext::ScopedDepth depth_guard(active_ctx);

	const int att_mode = active_ctx.formatting.collect_embedded_attachments;
	const bool collect_all = (!suppress_self && att_mode == EMBEDDED_ATTACHMENTS_ALL && canRecordAttachment(active_ctx));
	const bool collect_unparsed = (!suppress_self && att_mode == EMBEDDED_ATTACHMENTS_UNPARSED_ONLY && canRecordAttachment(active_ctx));

	try
	{
		PlainTextExtractor nested_extractor;
		nested_extractor.setFormattingStyle(ctx.formatting);
		nested_extractor.setXmlParseMode(ctx.xml_parse_mode);
		nested_extractor.setManageXmlParser(ctx.manage_xml_parser);
		nested_extractor.setVerboseLogging(ctx.verbose_logging);
		if (ctx.log_stream)
			nested_extractor.setLogStream(*ctx.log_stream);
		if (ctx.image_callback && ctx.formatting.parse_document_images)
			nested_extractor.setImageParserCallback(ctx.image_callback, ctx.image_user_data);
		if (ctx.archive_callback)
			nested_extractor.setArchiveParserCallback(ctx.archive_callback, ctx.archive_user_data);
		if (ctx.password_callback)
			nested_extractor.setPasswordCallback(ctx.password_callback, ctx.password_user_data);

		PlainTextExtractor::ParserType ext_type = PlainTextExtractor::PARSER_AUTO;
		if (!hint_name.empty())
			ext_type = nested_extractor.parserTypeByFileExtension(hint_name);

		PlainTextExtractor::ParserType content_type = PlainTextExtractor::PARSER_AUTO;
		bool sniffed = nested_extractor.parserTypeByFileContent(
			reinterpret_cast<const char*>(data), size, content_type);

		// Dispatch embedded archives (.zip / .7z / .rar / .bz2 / etc.) to external callback when registered
		if (ext_type == PlainTextExtractor::PARSER_ARCHIVE ||
		    (sniffed && content_type == PlainTextExtractor::PARSER_ARCHIVE &&
		     ext_type != PlainTextExtractor::PARSER_ODF_OOXML &&
		     ext_type != PlainTextExtractor::PARSER_XLSB &&
		     ext_type != PlainTextExtractor::PARSER_IWORK &&
		     ext_type != PlainTextExtractor::PARSER_OFD &&
		     ext_type != PlainTextExtractor::PARSER_UOF &&
		     ext_type != PlainTextExtractor::PARSER_XPS))
		{
			if (!ctx.archive_callback)
			{
				if (collect_all || collect_unparsed)
					appendAttachmentRecord(active_ctx, hint_name, data, size, "archive", false, false);
				if (ctx.verbose_logging && ctx.log_stream)
					*ctx.log_stream << "Skipping archive embedded object (" << hint_name << ").\n";
				return false;
			}
			++ctx.extracted_count;
			size_t arch_att_idx = static_cast<size_t>(-1);
			if (collect_all)
				arch_att_idx = appendAttachmentRecord(active_ctx, hint_name, data, size, "archive", false, false);
			EmbeddedExtractionContext archive_sub_ctx = ctx;
			archive_sub_ctx.depth = tls_scope.context().depth;
			archive_sub_ctx.extracted_count = 0;
			archive_sub_ctx.is_archive_boundary = true;
			archive_sub_ctx.attachments = NULL;
			EmbeddedExtractionContext::ScopedContext archive_tls_scope(archive_sub_ctx, true);
			std::string arch_text = ctx.archive_callback(
				hint_name.empty() ? "embedded_archive" : hint_name,
				reinterpret_cast<const char*>(data),
				size,
				ctx.archive_user_data);
			if (arch_att_idx != static_cast<size_t>(-1) && active_ctx.attachments && arch_att_idx < active_ctx.attachments->size())
				(*active_ctx.attachments)[arch_att_idx].addField("parsed_as_text", Variant(std::string(!arch_text.empty() ? "1" : "0")));
			else if (collect_unparsed && arch_text.empty() && canRecordAttachment(active_ctx))
				appendAttachmentRecord(active_ctx, hint_name, data, size, "archive", false, false);
			appendExtractedBlock(out_text, arch_text);
			return !arch_text.empty();
		}

		// Handle standalone embedded image via callback
		if (ext_type == PlainTextExtractor::PARSER_IMAGE ||
		    (sniffed && content_type == PlainTextExtractor::PARSER_IMAGE))
		{
			if (!ctx.image_callback || !ctx.formatting.parse_document_images)
			{
				if (collect_all || collect_unparsed)
					appendAttachmentRecord(active_ctx, hint_name, data, size, "image", false, false);
				return false;
			}
			++ctx.extracted_count;
			std::string img_text = ctx.image_callback(
				hint_name.empty() ? "embedded_image" : hint_name,
				reinterpret_cast<const char*>(data),
				size,
				ctx.image_user_data);
			if (collect_all)
				appendAttachmentRecord(active_ctx, hint_name, data, size, "image", !img_text.empty(), false);
			appendExtractedBlock(out_text, img_text);
			return !img_text.empty();
		}

		bool has_binary_doc_magic =
			(size >= 5 && std::memcmp(data, "%PDF-", 5) == 0) ||
			(size >= 8 && std::memcmp(data, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0) ||
			(size >= 4 && std::memcmp(data, "PK\x03\x04", 4) == 0);
		bool can_try_ext = (ext_type != PlainTextExtractor::PARSER_AUTO &&
		                    ext_type != PlainTextExtractor::PARSER_TXT &&
		                    ext_type != PlainTextExtractor::PARSER_ARCHIVE &&
		                    ext_type != PlainTextExtractor::PARSER_IMAGE);
		bool can_try_sniff = (sniffed &&
		                      content_type != PlainTextExtractor::PARSER_ARCHIVE &&
		                      content_type != PlainTextExtractor::PARSER_IMAGE);
		bool can_try_txt = !has_binary_doc_magic && !can_try_sniff && isTextLikeBuffer(data, size);
		if (!can_try_ext && !can_try_sniff && !can_try_txt)
		{
			if (collect_all || collect_unparsed)
				appendAttachmentRecord(active_ctx, hint_name, data, size, "binary", false, false);
			return false;
		}

		++ctx.extracted_count;
		const std::string category = (!can_try_ext && !can_try_sniff && can_try_txt) ? "text" : "document";
		size_t att_idx = static_cast<size_t>(-1);
		if (collect_all)
			att_idx = appendAttachmentRecord(active_ctx, hint_name, data, size, category, false, false);

		std::string nested_text;
		auto run_extract = [&]() -> bool {
			nested_text.clear();
			bool ok = false;
			if (can_try_ext)
			{
				ok = nested_extractor.processFile(
					ext_type, false,
					reinterpret_cast<const char*>(data), size, nested_text);
			}
			if (!ok && can_try_sniff && (!can_try_ext || content_type != ext_type))
			{
				ok = nested_extractor.processFile(
					content_type, false,
					reinterpret_cast<const char*>(data), size, nested_text);
			}
			if (!ok && can_try_txt)
			{
				ok = nested_extractor.processFile(
					PlainTextExtractor::PARSER_TXT, false,
					reinterpret_cast<const char*>(data), size, nested_text);
			}
			return ok;
		};

		bool extracted = run_extract();
		if (!extracted && nested_extractor.isEncrypted())
		{
			extracted = retryWithPasswordCandidates(ctx, hint_name, [&](const std::string& pw) {
				nested_extractor.setPassword(pw);
				return run_extract();
			});
		}
		const bool is_enc = !extracted && nested_extractor.isEncrypted();
		if (att_idx != static_cast<size_t>(-1) && active_ctx.attachments && att_idx < active_ctx.attachments->size())
		{
			(*active_ctx.attachments)[att_idx].addField("parsed_as_text", Variant(std::string(extracted && !nested_text.empty() ? "1" : "0")));
			(*active_ctx.attachments)[att_idx].addField("encrypted", Variant(std::string(is_enc ? "1" : "0")));
		}
		else if (collect_unparsed && !extracted && canRecordAttachment(active_ctx))
		{
			appendAttachmentRecord(active_ctx, hint_name, data, size, category, false, is_enc);
		}
		if (extracted)
		{
			appendExtractedBlock(out_text, nested_text);
			return !nested_text.empty();
		}
	}
	catch (...)
	{
		if (ctx.verbose_logging && ctx.log_stream)
			*ctx.log_stream << "Error extracting embedded object (" << hint_name << ").\n";
	}
	return false;
}

namespace
{
	template <typename ParserT>
	bool extractFromOLEStorageWithParser(ThreadSafeOLEStorage& storage,
	                                     const std::string& hint_name,
	                                     EmbeddedExtractionContext& ctx,
	                                     std::string& out_text)
	{
		++ctx.extracted_count;
		EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
		EmbeddedExtractionContext& active_ctx = tls_scope.context();
		EmbeddedExtractionContext::ScopedDepth depth_guard(active_ctx);
		const int att_mode = active_ctx.formatting.collect_embedded_attachments;
		size_t att_idx = static_cast<size_t>(-1);
		if (att_mode == EMBEDDED_ATTACHMENTS_ALL && canRecordAttachment(active_ctx))
			att_idx = appendAttachmentRecord(active_ctx, hint_name, NULL, 0, "document", false, false);
		try
		{
			ParserT parser("");
			parser.setVerboseLogging(ctx.verbose_logging);
			if (ctx.log_stream)
				parser.setLogStream(*ctx.log_stream);
			if (ctx.image_callback && ctx.formatting.parse_document_images)
				parser.setImageParserCallback(ctx.image_callback, ctx.image_user_data);
			std::string parsed_text = parser.plainText(storage, ctx.formatting);
			if (parser.error() && parser.encrypted())
			{
				bool unlocked = retryWithPasswordCandidates(ctx, hint_name, [&](const std::string& pw) {
					parser.setPassword(pw);
					parsed_text = parser.plainText(storage, ctx.formatting);
					return !parser.error();
				});
				if (!unlocked)
				{
					if (att_idx != static_cast<size_t>(-1) && active_ctx.attachments && att_idx < active_ctx.attachments->size())
						(*active_ctx.attachments)[att_idx].addField("encrypted", Variant(std::string("1")));
					else if (att_mode == EMBEDDED_ATTACHMENTS_UNPARSED_ONLY && canRecordAttachment(active_ctx))
						appendAttachmentRecord(active_ctx, hint_name, NULL, 0, "document", false, true);
					return false;
				}
			}
			if (!parser.error())
			{
				if (att_idx != static_cast<size_t>(-1) && active_ctx.attachments && att_idx < active_ctx.attachments->size())
					(*active_ctx.attachments)[att_idx].addField("parsed_as_text", Variant(std::string(!parsed_text.empty() ? "1" : "0")));
				appendExtractedBlock(out_text, parsed_text);
				return !parsed_text.empty();
			}
			if (att_mode == EMBEDDED_ATTACHMENTS_UNPARSED_ONLY && canRecordAttachment(active_ctx))
				appendAttachmentRecord(active_ctx, hint_name, NULL, 0, "document", false, false);
		}
		catch (...)
		{
		}
		return false;
	}
}

bool extractFromOLEStorage(ThreadSafeOLEStorage& storage,
                           const std::string& hint_name,
                           EmbeddedExtractionContext& ctx,
                           std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files)
		return false;
	if (!storage.isValid())
		return false;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return false;

	std::vector<std::string> entries;
	if (!storage.getStreamsAndStoragesList(entries))
		return false;

	const std::string clean_hint = sanitizeStreamName(hint_name);
	const std::string base_src = ctx.source_path.empty()
		? clean_hint
		: ((!clean_hint.empty() && clean_hint != ctx.source_path) ? (ctx.source_path + " -> " + clean_hint) : ctx.source_path);

	// 1. Direct MS Excel / Word / PowerPoint sub-storage (e.g. inside DOC ObjectPool or XLS MBD)
	if (hasActualStreamIgnoreCase(storage, entries, "Workbook") ||
	    hasActualStreamIgnoreCase(storage, entries, "Book"))
	{
		EmbeddedExtractionContext::ScopedSourceMeta src_meta(ctx, base_src, "");
		return extractFromOLEStorageWithParser<XLSParser>(storage, hint_name, ctx, out_text);
	}
	if (hasActualStreamIgnoreCase(storage, entries, "WordDocument"))
	{
		EmbeddedExtractionContext::ScopedSourceMeta src_meta(ctx, base_src, "");
		return extractFromOLEStorageWithParser<DOCParser>(storage, hint_name, ctx, out_text);
	}
	if (hasActualStreamIgnoreCase(storage, entries, "PowerPoint Document") ||
	    hasActualStreamIgnoreCase(storage, entries, "Text_Content"))
	{
		EmbeddedExtractionContext::ScopedSourceMeta src_meta(ctx, base_src, "");
		return extractFromOLEStorageWithParser<PPTParser>(storage, hint_name, ctx, out_text);
	}

	// 2. \x01Ole10Native wrapped payload
	std::string ole10_name;
	if (findActualStreamIgnoreCase(storage, entries, "\x01Ole10Native", ole10_name))
	{
		std::vector<unsigned char> raw_stream;
		if (readOLEStreamBytes(storage, ole10_name, ctx.max_bytes, raw_stream))
		{
			std::string native_name;
			std::string native_orig_path;
			std::vector<unsigned char> payload;
			if (parseOle10NativeWithOrigin(raw_stream.data(), raw_stream.size(), ctx.max_bytes, native_name, payload, &native_orig_path))
			{
				EmbeddedExtractionContext::ScopedSourceMeta src_meta(
					ctx, joinSourcePath(base_src, ole10_name), native_orig_path);
				return extractFromEmbeddedBuffer(
					payload.data(),
					payload.size(),
					!native_name.empty() ? native_name : hint_name,
					ctx,
					out_text);
			}
		}
	}

	// 3. Direct embedded payload streams (CONTENTS: PDF/RTF/etc., Package/package: OOXML, EmbeddedOdf: ODF .odt/.ods/.odp/.odg)
	std::string direct_stream_name;
	if (findDirectPayloadStreamName(storage, entries, direct_stream_name))
	{
		std::vector<unsigned char> payload;
		if (readOLEStreamBytes(storage, direct_stream_name, ctx.max_bytes, payload))
		{
			EmbeddedExtractionContext::ScopedSourceMeta src_meta(
				ctx, joinSourcePath(base_src, direct_stream_name), "");
			return extractFromEmbeddedBuffer(payload.data(), payload.size(), hint_name, ctx, out_text);
		}
	}

	return false;
}

namespace
{
	bool startsWith(const std::string& s, const char* prefix)
	{
		size_t plen = std::strlen(prefix);
		return s.size() >= plen && s.compare(0, plen, prefix) == 0;
	}

	bool endsWithCaseInsensitive(const std::string& s, const char* suffix)
	{
		size_t slen = s.size();
		size_t flen = std::strlen(suffix);
		if (slen < flen)
			return false;
		for (size_t i = 0; i < flen; ++i)
		{
			char a = s[slen - flen + i];
			char b = suffix[i];
			if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
			if (a != b)
				return false;
		}
		return true;
	}

	bool isOdfEmbeddedBinaryCandidate(const std::string& path)
	{
		if (path.empty() || path[path.size() - 1] == '/')
			return false;
		if (startsWith(path, "ObjectReplacements/") ||
		    path.find("/ObjectReplacements/") != std::string::npos ||
		    startsWith(path, "Thumbnails/") ||
		    path.find("/Thumbnails/") != std::string::npos ||
		    startsWith(path, "Pictures/") ||
		    path.find("/Pictures/") != std::string::npos ||
		    startsWith(path, "META-INF/") ||
		    startsWith(path, "Configurations2/"))
			return false;
		if (path == "mimetype" ||
		    endsWithCaseInsensitive(path, ".xml") ||
		    endsWithCaseInsensitive(path, ".rdf") ||
		    endsWithCaseInsensitive(path, ".svg"))
			return false;
		// ODF binary OLE objects live in "Object ..." or "Objects/..." or non-XML binary files
		return startsWith(path, "Object") || path.find("/Object") != std::string::npos;
	}

	bool hasStructuredContainerOrDocMagic(const std::string& data)
	{
		if (data.size() >= 8 &&
		    std::memcmp(data.data(), "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0)
			return true;
		if (data.size() >= 5 && std::memcmp(data.data(), "%PDF-", 5) == 0)
			return true;
		if (data.size() >= 4 && std::memcmp(data.data(), "PK\x03\x04", 4) == 0)
			return true;
		if (data.size() >= 5 && std::memcmp(data.data(), "{\\rtf", 5) == 0)
			return true;
		return false;
	}
}

bool extractEmfEmbeddedObjects(const unsigned char* data,
                                 size_t size,
                                 const std::string& hint_name,
                                 EmbeddedExtractionContext& ctx,
                                 std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files || !data || size < 8)
		return false;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return false;
	static const uint32_t kEmrEof = 0x0E;
	static const uint32_t kEmrComment = 0x46;
	static const uint32_t kEmrCommentMultiFormats = 0x40000004U;
	bool any = false;
	size_t off = 0;
	while (off + 8 <= size && ctx.extracted_count < ctx.max_count)
	{
		uint32_t rec_type = readU32LE(data + off);
		uint32_t rec_size = readU32LE(data + off + 4);
		if (rec_size < 8 || (rec_size & 3U) != 0 || rec_size > size - off)
			break;
		if (rec_type == kEmrEof)
			break;
		if (rec_type == kEmrComment && rec_size >= 40)
		{
			const unsigned char* rec = data + off;
			uint32_t data_size = readU32LE(rec + 8);
			if (data_size >= 28 && data_size <= rec_size - 12 &&
			    std::memcmp(rec + 12, "GDIC", 4) == 0 &&
			    readU32LE(rec + 16) == kEmrCommentMultiFormats)
			{
				uint32_t count_formats = readU32LE(rec + 36);
				uint32_t max_formats = (rec_size - 40) / 16U;
				if (count_formats > max_formats)
					count_formats = max_formats;
				for (uint32_t k = 0; k < count_formats && ctx.extracted_count < ctx.max_count; ++k)
				{
					size_t fmt_off = 40 + (size_t)k * 16;
					if (std::memcmp(rec + fmt_off, " FDP", 4) == 0 ||
					    std::memcmp(rec + fmt_off, "PDF ", 4) == 0)
					{
						uint32_t cb_data = readU32LE(rec + fmt_off + 8);
						uint32_t off_data = readU32LE(rec + fmt_off + 12);
						// [MS-EMF] 2.3.3.4: offData is relative to start of EmrCommentMultiFormats payload (rec + 12, where "GDIC" begins).
						size_t min_off_data = 28 + (size_t)count_formats * 16;
						if (off_data >= min_off_data && off_data <= rec_size - 12 &&
						    cb_data > 0 && cb_data <= ctx.max_bytes &&
						    cb_data <= (rec_size - 12 - off_data))
						{
							const unsigned char* pdf_ptr = rec + 12 + off_data;
							if (extractFromEmbeddedBuffer(pdf_ptr, cb_data, hint_name + ".pdf", ctx, out_text))
								any = true;
						}
					}
				}
			}
		}
		off += rec_size;
	}
	return any;
}

bool extractOfficeArtDrawingEmbeddings(const std::vector<unsigned char>& dgg_data,
                                       EmbeddedExtractionContext& ctx,
                                       std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files || dgg_data.size() < 8)
		return false;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return false;

	struct ZlibStreamGuard
	{
		z_stream zs;
		bool active;
		ZlibStreamGuard() : active(false) { std::memset(&zs, 0, sizeof(zs)); }
		~ZlibStreamGuard() { if (active) inflateEnd(&zs); }
	};

	bool any = false;
	int emf_index = 0;
	size_t total_emf_bytes = 0;
	for (size_t i = 0;
	     i + 8 <= dgg_data.size() &&
	     ctx.extracted_count < ctx.max_count &&
	     emf_index < ctx.max_count &&
	     total_emf_bytes < ctx.max_bytes; )
	{
		uint16_t ver_inst = (uint16_t)dgg_data[i] | ((uint16_t)dgg_data[i + 1] << 8);
		uint16_t rec_type = (uint16_t)dgg_data[i + 2] | ((uint16_t)dgg_data[i + 3] << 8);
		uint32_t rec_len = readU32LE(&dgg_data[i + 4]);
		uint16_t ver = ver_inst & 0x0F;

		if (ver == 0x0F)
		{
			i += 8;
			continue;
		}
		if ((size_t)rec_len > dgg_data.size() - (i + 8))
			break;

		if (rec_type == 0xF007) // OfficeArtFBSE
		{
			size_t fbse_end = i + 8 + (size_t)rec_len;
			if (rec_len >= 36)
			{
				size_t cb_name = dgg_data[i + 8 + 33];
				if (cb_name <= (size_t)rec_len - 36)
				{
					size_t blip_off = i + 8 + 36 + cb_name;
					if (blip_off + 8 <= fbse_end)
					{
						uint16_t b_ver_inst = (uint16_t)dgg_data[blip_off] | ((uint16_t)dgg_data[blip_off + 1] << 8);
						uint16_t b_rec_type = (uint16_t)dgg_data[blip_off + 2] | ((uint16_t)dgg_data[blip_off + 3] << 8);
						uint32_t b_rec_len = readU32LE(&dgg_data[blip_off + 4]);
						uint16_t b_inst = b_ver_inst >> 4;
						// [MS-ODRAW] 2.2.24: OfficeArtBlipEMF (0xF01A), recInstance 0x3D4 (1 UID) or 0x3D5 (2 UIDs)
						if (b_rec_type == 0xF01A &&
						    (b_inst == 0x3D4 || b_inst == 0x3D5) &&
						    (size_t)b_rec_len <= fbse_end - (blip_off + 8))
						{
							size_t uid_bytes = (b_inst == 0x3D5) ? 32 : 16;
							if ((size_t)b_rec_len > uid_bytes + 34)
							{
								const unsigned char* mh = &dgg_data[blip_off + 8 + uid_bytes];
								uint32_t cb_size = readU32LE(mh);
								uint32_t cb_save = readU32LE(mh + 28);
								uint8_t f_compression = mh[32];
								size_t payload_off = blip_off + 8 + uid_bytes + 34;
								size_t avail = (size_t)b_rec_len - (uid_bytes + 34);
								size_t comp_len = (cb_save > 0 && (size_t)cb_save <= avail) ? (size_t)cb_save : avail;
								if (comp_len > 0)
								{
									size_t remaining_budget = ctx.max_bytes - total_emf_bytes;
									if (f_compression == 0xFE) // msocompressionNone
									{
										if (comp_len <= remaining_budget)
										{
											++emf_index;
											total_emf_bytes += comp_len;
											std::string hint = "xls/drawing_emf_" + std::to_string(emf_index);
											if (extractEmfEmbeddedObjects(&dgg_data[payload_off], comp_len, hint, ctx, out_text))
												any = true;
										}
									}
									else if (f_compression == 0x00 && cb_size > 0 && (size_t)cb_size <= remaining_budget) // zlib deflate
									{
										if (comp_len <= (size_t)UINT_MAX)
										{
											++emf_index;
											size_t max_uncomp = std::min<size_t>((size_t)cb_size, remaining_budget);
											ZlibStreamGuard zguard;
											zguard.zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(&dgg_data[payload_off]));
											zguard.zs.avail_in = (uInt)comp_len;
											if (inflateInit(&zguard.zs) == Z_OK)
											{
												zguard.active = true;
												std::vector<unsigned char> emf_buf;
												emf_buf.reserve(std::min<size_t>(max_uncomp, 256U * 1024U));
												unsigned char chunk[32768];
												bool ok = false;
												for (;;)
												{
													zguard.zs.next_out = chunk;
													zguard.zs.avail_out = sizeof(chunk);
													int zret = inflate(&zguard.zs, Z_NO_FLUSH);
													size_t produced = sizeof(chunk) - zguard.zs.avail_out;
													if (produced > max_uncomp - emf_buf.size())
														break;
													if (produced > 0)
														emf_buf.insert(emf_buf.end(), chunk, chunk + produced);
													if (zret == Z_STREAM_END)
													{
														ok = true;
														break;
													}
													if (zret != Z_OK || (zguard.zs.avail_in == 0 && produced == 0))
														break;
												}
												total_emf_bytes += emf_buf.size();
												if (ok && !emf_buf.empty())
												{
													std::string hint = "xls/drawing_emf_" + std::to_string(emf_index);
													if (extractEmfEmbeddedObjects(emf_buf.data(), emf_buf.size(), hint, ctx, out_text))
														any = true;
												}
											}
										}
									}
								}
							}
						}
					}
				}
			}
			i = fbse_end;
		}
		else
		{
			i += 8 + (size_t)rec_len;
		}
	}
	return any;
}

bool extractFromEmbeddedContainerBuffer(const unsigned char* data,
                                        size_t size,
                                        const std::string& hint_name,
                                        EmbeddedExtractionContext& ctx,
                                        std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files || !data || size == 0 || size > ctx.max_bytes)
		return false;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return false;

	const std::string clean_hint = sanitizeStreamName(hint_name);
	const std::string container_src = ctx.source_path.empty()
		? clean_hint
		: ((!clean_hint.empty() && clean_hint != ctx.source_path) ? (ctx.source_path + " -> " + clean_hint) : ctx.source_path);
	EmbeddedExtractionContext::ScopedSourceMeta container_meta(ctx, container_src, "");

	if (size >= 16 && std::memcmp(data, "ActiveMime", 10) == 0)
	{
		return extractFromMsoBuffer(data, size, hint_name, ctx, out_text);
	}

	static const unsigned char kOle2Magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
	if (size >= 8 && std::memcmp(data, kOle2Magic, 8) == 0)
	{
		ThreadSafeOLEStorage storage(reinterpret_cast<const char*>(data), size);
		if (storage.isValid())
		{
			std::vector<std::string> entries;
			if (storage.getStreamsAndStoragesList(entries))
			{
				std::string unused_stream;
				if (findActualStreamIgnoreCase(storage, entries, "\x01Ole10Native", unused_stream) ||
				    findDirectPayloadStreamName(storage, entries, unused_stream))
				{
					return extractFromOLEStorage(storage, hint_name, ctx, out_text);
				}
				if (!hasActualStreamIgnoreCase(storage, entries, "WordDocument") &&
				    !hasActualStreamIgnoreCase(storage, entries, "Workbook") &&
				    !hasActualStreamIgnoreCase(storage, entries, "Book") &&
				    !hasActualStreamIgnoreCase(storage, entries, "PowerPoint Document"))
				{
					if (extractFromMsoOLEStorage(storage, hint_name, ctx, out_text))
						return true;
				}
			}
		}
	}
	return extractFromEmbeddedBuffer(data, size, hint_name, ctx, out_text);
}

bool extractFromMsoBuffer(const unsigned char* data,
                          size_t size,
                          const std::string& hint_name,
                          EmbeddedExtractionContext& ctx,
                          std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files || !data || size < 16 || size > ctx.max_bytes)
		return false;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return false;

	if (std::memcmp(data, "ActiveMime", 10) == 0)
	{
		EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
		EmbeddedExtractionContext::ScopedDepth depth_guard(tls_scope.context());
		EmbeddedExtractionContext& active_ctx = tls_scope.context();
		++active_ctx.extracted_count;

		const size_t scan_limit = std::min<size_t>(size, 128);
		for (size_t off = 12; off + 2 < scan_limit; ++off)
		{
			if (!looksLikeZlibHeader(data + off, size - off))
				continue;
			std::vector<unsigned char> inflated;
			if (inflateZlibBounded(data + off, size - off, active_ctx.max_bytes, inflated))
			{
				return extractFromEmbeddedContainerBuffer(inflated.data(), inflated.size(), hint_name, active_ctx, out_text);
			}
		}
		return false;
	}

	static const unsigned char kOle2Magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
	if (std::memcmp(data, kOle2Magic, 8) == 0)
	{
		ThreadSafeOLEStorage storage(reinterpret_cast<const char*>(data), size);
		if (storage.isValid())
			return extractFromMsoOLEStorage(storage, hint_name, ctx, out_text);
	}
	return false;
}

void extractZipEmbeddings(DocToTextUnzip& zipfile,
                          bool is_ooxml,
                          EmbeddedExtractionContext& ctx,
                          std::string& out_text)
{
	if (!ctx.formatting.parse_embedded_files)
		return;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return;

	std::vector<std::string> files;
	if (!zipfile.getFileList(files))
		return;
	std::sort(files.begin(), files.end());

	for (size_t i = 0; i < files.size(); ++i)
	{
		if (ctx.extracted_count >= ctx.max_count)
			break;
		const std::string& path = files[i];
		if (path.empty() || path[path.size() - 1] == '/')
			continue;

		bool match = false;
		bool is_emf_media = false;
		if (is_ooxml)
		{
			match = startsWith(path, "word/embeddings/") ||
			        startsWith(path, "xl/embeddings/") ||
			        startsWith(path, "ppt/embeddings/");
			if (!match && endsWithCaseInsensitive(path, ".emf") &&
			    (startsWith(path, "word/media/") ||
			     startsWith(path, "xl/media/") ||
			     startsWith(path, "ppt/media/")))
			{
				is_emf_media = true;
			}
		}
		else
		{
			match = isOdfEmbeddedBinaryCandidate(path);
		}
		if (!match && !is_emf_media)
			continue;

		unsigned long entry_size = 0;
		if (zipfile.getFileSize(path, entry_size) && entry_size > ctx.max_bytes)
		{
			if (ctx.verbose_logging && ctx.log_stream)
				*ctx.log_stream << "Skipping oversized zip embedding (" << path << "): " << entry_size << " bytes.\n";
			continue;
		}

		std::string payload;
		int read_limit = (ctx.max_bytes < (size_t)INT_MAX) ? (int)(ctx.max_bytes + 1) : 0;
		if (!zipfile.read(path, &payload, read_limit) || payload.empty())
			continue;
		if (payload.size() > ctx.max_bytes)
		{
			if (ctx.verbose_logging && ctx.log_stream)
				*ctx.log_stream << "Skipping oversized zip embedding (" << path << "): exceeds max_bytes.\n";
			continue;
		}
		if (is_emf_media)
		{
			extractEmfEmbeddedObjects(
				reinterpret_cast<const unsigned char*>(payload.data()),
				payload.size(),
				path,
				ctx,
				out_text);
			continue;
		}
		if (!is_ooxml && !hasStructuredContainerOrDocMagic(payload))
			continue;

		extractFromEmbeddedContainerBuffer(
			reinterpret_cast<const unsigned char*>(payload.data()),
			payload.size(),
			path,
			ctx,
			out_text);
	}
}

namespace
{
	bool readLenPrefixedAnsi(const unsigned char* data, size_t size, size_t& pos, std::string& out)
	{
		if (size - pos < 4)
			return false;
		uint32_t len = readU32LE(data + pos);
		pos += 4;
		if (len > size - pos)
			return false;
		out.assign(reinterpret_cast<const char*>(data + pos), len);
		while (!out.empty() && out[out.size() - 1] == '\0')
			out.erase(out.size() - 1);
		pos += len;
		return true;
	}

	void appendUtf8CodePoint(uint32_t cp, std::string& out)
	{
		if (cp <= 0x7Fu)
		{
			out.push_back(static_cast<char>(cp));
		}
		else if (cp <= 0x7FFu)
		{
			out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
		else if (cp >= 0xD800u && cp <= 0xDFFFu)
		{
			// Skip unpaired UTF-16 surrogates
		}
		else if (cp <= 0xFFFFu)
		{
			out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
		else if (cp <= 0x10FFFFu)
		{
			out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
	}

	void decodeUtf16LeName(const unsigned char* p, uint32_t code_units, std::string& out)
	{
		out.clear();
		for (uint32_t i = 0; i < code_units; ++i)
		{
			uint16_t ch = readU16LE(p + static_cast<size_t>(i) * 2);
			if (ch == 0)
				break;
			if (ch >= 0xD800u && ch <= 0xDBFFu && i + 1 < code_units)
			{
				uint16_t lo = readU16LE(p + static_cast<size_t>(i + 1) * 2);
				if (lo >= 0xDC00u && lo <= 0xDFFFu)
				{
					uint32_t cp = 0x10000u +
					              ((static_cast<uint32_t>(ch - 0xD800u) << 10) |
					               static_cast<uint32_t>(lo - 0xDC00u));
					appendUtf8CodePoint(cp, out);
					++i;
					continue;
				}
			}
			appendUtf8CodePoint(ch, out);
		}
	}

	bool parseOle1Package(const unsigned char* pkg,
	                      size_t pkg_size,
	                      size_t max_bytes,
	                      std::string& out_name,
	                      const unsigned char*& out_payload,
	                      size_t& out_payload_size)
	{
		out_name.clear();
		out_payload = NULL;
		out_payload_size = 0;
		if (!pkg || pkg_size < 16 || pkg_size > max_bytes)
			return false;
		size_t pos = 2; // 2B type
		std::string display_name;
		std::string icon_path;
		std::string ansi_file_path;
		if (!readCStr(pkg, pkg_size, pos, display_name))
			return false;
		if (!readCStr(pkg, pkg_size, pos, icon_path))
			return false;
		if (pkg_size - pos < 8)
			return false;
		pos += 2; // iconIndex
		uint16_t pkg_type = readU16LE(pkg + pos);
		pos += 2;
		if (pkg_type != 3) // 1 = link, 3 = embedded object
			return false;
		pos += 4; // filePathLen
		if (!readCStr(pkg, pkg_size, pos, ansi_file_path))
			return false;
		if (pkg_size - pos < 4)
			return false;
		uint32_t data_size = readU32LE(pkg + pos);
		pos += 4;
		if (data_size == 0 || data_size > max_bytes || data_size > pkg_size - pos)
			return false;
		out_payload = pkg + pos;
		out_payload_size = data_size;
		pos += data_size;

		std::string unicode_path;
		if (pkg_size - pos >= 4)
		{
			uint32_t unicode_chars = readU32LE(pkg + pos);
			pos += 4;
			if (unicode_chars > 0 && unicode_chars <= 4096 &&
			    static_cast<size_t>(unicode_chars) * 2 <= pkg_size - pos)
			{
				decodeUtf16LeName(pkg + pos, unicode_chars, unicode_path);
			}
		}
		std::string chosen = !unicode_path.empty()
			? unicode_path
			: (!display_name.empty() ? display_name : ansi_file_path);
		out_name = baseFileName(chosen);
		return true;
	}
}

bool extractOle1ObjData(const unsigned char* data,
                        size_t size,
                        EmbeddedExtractionContext& ctx,
                        std::string& out_text)
{
	out_text.clear();
	if (!ctx.formatting.parse_embedded_files || !data || size < 20 || size > ctx.max_bytes)
		return false;
	if (ctx.depth >= ctx.max_depth || ctx.extracted_count >= ctx.max_count)
		return false;

	size_t pos = 4; // OLE 1.0 version
	uint32_t format_id = readU32LE(data + pos);
	pos += 4;
	if (format_id != 2) // 2 = embedded, 1 = linked
		return false;

	std::string class_name;
	std::string topic_name;
	std::string item_name;
	if (!readLenPrefixedAnsi(data, size, pos, class_name))
		return false;
	if (!readLenPrefixedAnsi(data, size, pos, topic_name))
		return false;
	if (!readLenPrefixedAnsi(data, size, pos, item_name))
		return false;

	if (size - pos < 4)
		return false;
	uint32_t data_size = readU32LE(data + pos);
	pos += 4;
	if (data_size == 0 || data_size > ctx.max_bytes || data_size > size - pos)
		return false;

	const unsigned char* payload = data + pos;
	if (data_size >= 8 && std::memcmp(payload, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0)
	{
		ThreadSafeOLEStorage storage(reinterpret_cast<const char*>(payload), data_size);
		if (storage.isValid())
			return extractFromOLEStorage(storage, class_name, ctx, out_text);
		return false;
	}
	if (asciiEqualsIgnoreCase(class_name, "Package"))
	{
		std::string hint_name;
		const unsigned char* pkg_payload = NULL;
		size_t pkg_payload_size = 0;
		if (!parseOle1Package(payload, data_size, ctx.max_bytes, hint_name, pkg_payload, pkg_payload_size))
			return false;
		return extractFromEmbeddedBuffer(pkg_payload, pkg_payload_size, hint_name, ctx, out_text);
	}
	return extractFromEmbeddedBuffer(payload, data_size, class_name, ctx, out_text);
}

}
