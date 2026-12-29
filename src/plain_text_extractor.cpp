/****************************************************************************
**
** DocToText - Converts DOC, XLS, XLSB, PPT, RTF, ODF (ODT, ODS, ODP),
**             OOXML (DOCX, XLSX, PPTX), iWork (PAGES, NUMBERS, KEYNOTE),
**             ODFXML (FODP, FODS, FODT), PDF, EML and HTML documents to plain text.
**             Extracts metadata and annotations.
**
** Copyright (c) 2006-2013, SILVERCODERS(R)
** http://silvercoders.com
**
** Project homepage: http://silvercoders.com/en/products/doctotext
**
** This program may be distributed and/or modified under the terms of the
** GNU General Public License version 2 as published by the Free Software
** Foundation and appearing in the file COPYING.GPL included in the
** packaging of this file.
**
** Please remember that any attempt to workaround the GNU General Public
** License using wrappers, pipes, client/server protocols, and so on
** is considered as license violation. If your program, published on license
** other than GNU General Public License version 2, calls some part of this
** code directly or indirectly, you have to buy commercial license.
** If you do not like our point of view, simply do not use the product.
**
** Licensees holding valid commercial license for this product
** may use this file in accordance with the license published by
** SILVERCODERS and appearing in the file COPYING.COM
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
**
*****************************************************************************/

#include "plain_text_extractor.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <set>
#include "doc_parser.h"
#include "embedded_object_extractor.h"
#include "eml_parser.h"
#include "html_parser.h"
#include "iwork_parser.h"
#include "pdf_parser.h"
#include "ppt_parser.h"
#include "rtf_parser.h"
#include "odf_ooxml_parser.h"
#include "odfxml_parser.h"
#include "ofd_parser.h"
#include "uof_parser.h"
#include "xps_parser.h"
#include "officexml_parser.h"
#include "cebx_parser.h"
#include <iostream>
#include <memory>
#include <stdio.h>
#include <sstream>
#include <fstream>
#include <sys/stat.h>
#include <time.h>
#ifdef WIN32
	#include <windows.h>
	#include "accctrl.h"
	#include "aclapi.h"
#else
	#include <pwd.h>
#endif
#include "xls_parser.h"
#include "xlsb_parser.h"
#include "txt_parser.h"
#include "oshared.h"
#include "thread_safe_ole_storage.h"

using namespace doctotext;

namespace
{
	std::string toLowerAsciiStr(std::string s)
	{
		for (size_t i = 0; i < s.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(s[i]);
			if (c >= 'A' && c <= 'Z')
				s[i] = static_cast<char>(c - 'A' + 'a');
		}
		return s;
	}

	bool endsWithIgnoreCase(const std::string& s, const std::string& suffix)
	{
		if (s.size() < suffix.size())
			return false;
		return toLowerAsciiStr(s.substr(s.size() - suffix.size())) == toLowerAsciiStr(suffix);
	}

	int hexDigitValue(char c)
	{
		if (c >= '0' && c <= '9')
			return c - '0';
		if (c >= 'a' && c <= 'f')
			return c - 'a' + 10;
		if (c >= 'A' && c <= 'F')
			return c - 'A' + 10;
		return -1;
	}

	bool percentDecodeRelativePath(const std::string& raw, std::string& out)
	{
		out.clear();
		out.reserve(raw.size());
		for (size_t i = 0; i < raw.size(); ++i)
		{
			char ch = raw[i];
			if (ch == '\0')
				return false;
			if (ch == '%' && i + 2 < raw.size())
			{
				int hi = hexDigitValue(raw[i + 1]);
				int lo = hexDigitValue(raw[i + 2]);
				if (hi >= 0 && lo >= 0)
				{
					unsigned char decoded = static_cast<unsigned char>((hi << 4) | lo);
					if (decoded == 0)
						return false;
					out.push_back(static_cast<char>(decoded));
					i += 2;
					continue;
				}
			}
			out.push_back(ch);
		}
		return true;
	}

	bool hasSchemeOrDrivePrefix(const std::string& p)
	{
		if (p.empty())
			return false;
		if (p[0] == '/' || p[0] == '\\')
			return true;
		if (p.find("://") != std::string::npos)
			return true;
		size_t first_sep = p.find_first_of("/\\");
		std::string first_seg = (first_sep == std::string::npos) ? p : p.substr(0, first_sep);
		if (first_seg.find(':') != std::string::npos)
			return true;
		return false;
	}

	bool resolveSafeCompanionPath(const std::string& base_file_path,
	                              const std::string& raw_href,
	                              std::string& out_norm_rel,
	                              std::string& out_full_path)
	{
		out_norm_rel.clear();
		out_full_path.clear();
		if (base_file_path.empty() || raw_href.empty())
			return false;

		std::string trimmed = raw_href;
		size_t ws_first = trimmed.find_first_not_of(" \t\r\n");
		if (ws_first == std::string::npos)
			return false;
		size_t ws_last = trimmed.find_last_not_of(" \t\r\n");
		trimmed = trimmed.substr(ws_first, ws_last - ws_first + 1);
		size_t q_or_h = trimmed.find_first_of("?#");
		if (q_or_h != std::string::npos)
			trimmed.resize(q_or_h);
		if (trimmed.empty() || hasSchemeOrDrivePrefix(trimmed))
			return false;

		std::string decoded;
		if (!percentDecodeRelativePath(trimmed, decoded))
			return false;
		if (decoded.empty() || hasSchemeOrDrivePrefix(decoded))
			return false;

		std::vector<std::string> parts;
		size_t start = 0;
		while (start <= decoded.size())
		{
			size_t sep = decoded.find_first_of("/\\", start);
			std::string seg = (sep == std::string::npos)
				? decoded.substr(start)
				: decoded.substr(start, sep - start);
			if (seg == "..")
				return false;
			if (!seg.empty() && seg != ".")
				parts.push_back(seg);
			if (sep == std::string::npos)
				break;
			start = sep + 1;
		}
		if (parts.empty())
			return false;

		for (size_t i = 0; i < parts.size(); ++i)
		{
			if (i > 0)
				out_norm_rel.push_back('/');
			out_norm_rel += parts[i];
		}

		size_t last_slash = base_file_path.find_last_of("/\\");
		std::string parent_dir = (last_slash == std::string::npos)
			? std::string()
			: base_file_path.substr(0, last_slash + 1);
		out_full_path = parent_dir + out_norm_rel;
		return true;
	}

	FILE* openBinaryFilePortable(const std::string& path)
	{
	#ifdef WIN32
		auto try_wide_open = [](UINT codepage, DWORD flags, const std::string& src) -> FILE* {
			int wlen = MultiByteToWideChar(codepage, flags, src.c_str(), -1, NULL, 0);
			if (wlen <= 0)
				return NULL;
			std::vector<wchar_t> wpath(static_cast<size_t>(wlen));
			if (MultiByteToWideChar(codepage, flags, src.c_str(), -1, &wpath[0], wlen) <= 0)
				return NULL;
			return _wfopen(&wpath[0], L"rb");
		};
		if (FILE* wf = try_wide_open(CP_UTF8, MB_ERR_INVALID_CHARS, path))
			return wf;
		if (FILE* af = try_wide_open(CP_ACP, 0, path))
			return af;
		return NULL;
	#else
		return fopen(path.c_str(), "rb");
	#endif
	}

	bool readBoundedBinaryFile(const std::string& path, size_t max_bytes, std::string& out_data)
	{
		out_data.clear();
		FILE* f = openBinaryFilePortable(path);
		if (!f)
			return false;

		const size_t kChunk = 16384;
		char buf[kChunk];
		bool exceeded = false;
		while (true)
		{
			size_t n = fread(buf, 1, sizeof(buf), f);
			if (n == 0)
				break;
			if (out_data.size() + n > max_bytes)
			{
				exceeded = true;
				break;
			}
			out_data.append(buf, n);
		}
		bool io_err = (ferror(f) != 0);
		fclose(f);
		if (exceeded || io_err || out_data.empty())
		{
			out_data.clear();
			return false;
		}
		return true;
	}

	bool readFileHeaderPrefix(const std::string& path, char* out_buf, size_t buf_cap, size_t& out_len)
	{
		out_len = 0;
		FILE* f = openBinaryFilePortable(path);
		if (!f)
			return false;
		out_len = fread(out_buf, 1, buf_cap, f);
		fclose(f);
		return out_len > 0;
	}

	bool looksLikeMimeStart(const char* data, size_t len)
	{
		if (!data || len < 16)
			return false;
		size_t check_len = std::min<size_t>(len, 512);
		std::string head(data, check_len);
		std::string low = toLowerAsciiStr(head);
		return low.compare(0, 13, "mime-version:") == 0 ||
		       low.compare(0, 5, "from:") == 0 ||
		       low.find("\nmime-version:") != std::string::npos ||
		       (low.compare(0, 13, "content-type:") == 0 && low.find("multipart/") != std::string::npos);
	}

	void appendEmbeddedSeparator(std::string& dst, const std::string& src)
	{
		if (src.empty())
			return;
		if (!dst.empty() && dst.back() != '\n')
			dst.push_back('\n');
		dst += src;
	}
}

struct PlainTextExtractor::Implementation
{
	ParserType m_parser_type;
	FormattingStyle m_formatting_style;
	bool m_parse_embedded_override;
	bool m_parse_doc_images_override;
	bool m_collect_embedded_override;
	XmlParseMode m_xml_parse_mode;
	bool m_verbose_logging;
	std::ostream* m_log_stream;
	bool m_manage_xml_parser;
	std::vector<Link> m_links;
	std::vector<Attachment> m_attachments;
	ImageParserCallback m_image_callback;
	void* m_image_user_data;
	ArchiveParserCallback m_archive_callback;
	void* m_archive_user_data;
	bool m_is_encrypted;
	bool m_has_password;
	std::string m_password;
	PasswordCallback m_password_callback;
	void* m_password_user_data;
	std::string m_source_path_hint;
	PlainTextExtractor* m_interf;
	ODFOOXMLParser* m_probed_odfooxml;

	EmbeddedExtractionContext buildEmbeddedContext()
	{
		EmbeddedExtractionContext ctx;
		ctx.formatting = m_formatting_style;
		ctx.xml_parse_mode = m_xml_parse_mode;
		ctx.manage_xml_parser = m_manage_xml_parser;
		ctx.verbose_logging = m_verbose_logging;
		ctx.log_stream = m_log_stream;
		ctx.image_callback = m_image_callback;
		ctx.image_user_data = m_image_user_data;
		ctx.archive_callback = m_archive_callback;
		ctx.archive_user_data = m_archive_user_data;
		ctx.has_password = m_has_password;
		ctx.password = m_password;
		ctx.password_callback = m_password_callback;
		ctx.password_user_data = m_password_user_data;
		ctx.attachments = &m_attachments;
		return ctx;
	}

	ODFOOXMLParser* consumeProbedOdf()
	{
		ODFOOXMLParser* p = m_probed_odfooxml;
		m_probed_odfooxml = NULL;
		return p;
	}

	struct ScopedProbedOdf
	{
		Implementation* impl;
		ODFOOXMLParser* prev;
		ScopedProbedOdf(Implementation* i, ODFOOXMLParser* p) : impl(i), prev(i->m_probed_odfooxml)
		{
			impl->m_probed_odfooxml = p;
		}
		~ScopedProbedOdf()
		{
			impl->m_probed_odfooxml = prev;
		}
		ScopedProbedOdf(const ScopedProbedOdf&) = delete;
		ScopedProbedOdf& operator=(const ScopedProbedOdf&) = delete;
	};

	static void secureZeroString(std::string& s)
	{
		volatile char* p = s.empty() ? NULL : &s[0];
		for (size_t i = 0; i < s.size(); ++i)
			p[i] = '\0';
		s.clear();
	}

	struct ScopedImplPassword
	{
		Implementation* impl;
		EmbeddedExtractionContext& outer_ctx;
		bool prev_impl_has_pw;
		std::string prev_impl_pw;
		bool prev_ctx_has_pw;
		std::string prev_ctx_pw;

		ScopedImplPassword(Implementation* i, EmbeddedExtractionContext& ctx, const std::string& pw)
			: impl(i),
			  outer_ctx(ctx),
			  prev_impl_has_pw(i->m_has_password),
			  prev_impl_pw(i->m_password),
			  prev_ctx_has_pw(ctx.has_password),
			  prev_ctx_pw(ctx.password)
		{
			impl->m_has_password = true;
			impl->m_password = pw;
			outer_ctx.has_password = true;
			outer_ctx.password = pw;
		}
		~ScopedImplPassword()
		{
			secureZeroString(impl->m_password);
			secureZeroString(outer_ctx.password);
			impl->m_has_password = prev_impl_has_pw;
			impl->m_password = prev_impl_pw;
			outer_ctx.has_password = prev_ctx_has_pw;
			outer_ctx.password = prev_ctx_pw;
			secureZeroString(prev_impl_pw);
			secureZeroString(prev_ctx_pw);
		}
		ScopedImplPassword(const ScopedImplPassword&) = delete;
		ScopedImplPassword& operator=(const ScopedImplPassword&) = delete;
	};

	bool runSingleParser(ParserType parser_type,
	                     const std::string* file_name,
	                     const char* buffer,
	                     size_t size,
	                     std::string& text);

	template <typename RunFn>
	bool runWithFallbackAndPasswordRetry(ParserType parser_type,
	                                     bool fallback,
	                                     const std::string& file_hint,
	                                     std::string& text,
	                                     RunFn run_once,
	                                     bool& out_fallback_needed)
	{
		out_fallback_needed = false;
		m_is_encrypted = false;
		m_attachments.clear();

		// Only run top-level dictionary retries outside embedded extraction so nested callers do not multiply attempts.
		EmbeddedExtractionContext* prev_ctx = EmbeddedExtractionContext::current();
		const bool is_top_level = (prev_ctx == NULL);
		EmbeddedExtractionContext outer_ctx = buildEmbeddedContext();
		bool override_tls = false;
		if (prev_ctx != NULL)
		{
			override_tls =
				(prev_ctx->is_archive_boundary ||
				 outer_ctx.archive_callback != prev_ctx->archive_callback ||
				 outer_ctx.archive_user_data != prev_ctx->archive_user_data ||
				 outer_ctx.image_callback != prev_ctx->image_callback ||
				 outer_ctx.image_user_data != prev_ctx->image_user_data ||
				 outer_ctx.password_callback != prev_ctx->password_callback ||
				 outer_ctx.password_user_data != prev_ctx->password_user_data ||
				 outer_ctx.formatting.parse_embedded_files != prev_ctx->formatting.parse_embedded_files ||
				 outer_ctx.formatting.parse_document_images != prev_ctx->formatting.parse_document_images ||
				 outer_ctx.formatting.collect_embedded_attachments != prev_ctx->formatting.collect_embedded_attachments);
			if (override_tls)
				outer_ctx.depth = prev_ctx->depth;
		}
		EmbeddedExtractionContext::ScopedContext outer_tls_scope(outer_ctx, override_tls);

		bool error = run_once(text);
		if (error && m_is_encrypted && is_top_level && !m_has_password && m_password_callback != NULL)
		{
			static const int kMaxTopLevelCandidates = 10000;
			const char* hint = file_hint.empty() ? "document" : file_hint.c_str();
			for (int i = 0; i < kMaxTopLevelCandidates; ++i)
			{
				const char* cand = m_password_callback(hint, i, m_password_user_data);
				if (cand == NULL)
					break;
				std::string cand_str(cand);
				text.clear();
				m_attachments.clear();
				m_links.clear();
				m_is_encrypted = false;
				ScopedImplPassword pw_guard(this, outer_ctx, cand_str);
				bool matched = !run_once(text);
				secureZeroString(cand_str);
				if (matched)
					return true;
			}
			m_is_encrypted = true;
			return false;
		}

		if (error && fallback && !m_is_encrypted &&
		    parser_type != PARSER_ARCHIVE && parser_type != PARSER_IMAGE)
		{
			out_fallback_needed = true;
		}
		return !error;
	}

	bool isRTF(RTFParser& rtf, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			rtf.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			rtf.setLogStream(*m_log_stream);
		bool is_rtf = rtf.isRTF();
		if (rtf.error())
		{
			error = true;
			return false;
		}
		if (is_rtf)
		{
			parser_type = PARSER_RTF;
			return true;
		}
		return false;
	}

	bool isODFOOXML(ODFOOXMLParser& odfooxml, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			odfooxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			odfooxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			odfooxml.setManageXmlParser(false);
		bool is_odfooxml = odfooxml.isODFOOXML();
		if (odfooxml.error())
		{
			error = true;
			return false;
		}
		if (is_odfooxml)
		{
			parser_type = PARSER_ODF_OOXML;
			return true;
		}
		return false;
	}

	bool isXLS(XLSParser& xls, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			xls.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xls.setLogStream(*m_log_stream);
		bool is_xls = xls.isXLS();
		if (xls.error())
		{
			error = true;
			return false;
		}
		if (is_xls)
		{
			parser_type = PARSER_XLS;
			return true;
		}
		return false;
	}

	bool isDOC(DOCParser& doc, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			doc.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			doc.setLogStream(*m_log_stream);
		bool is_doc = doc.isDOC();
		if (doc.error())
		{
			error = true;
			return false;
		}
		if (is_doc)
		{
			parser_type = PARSER_DOC;
			return true;
		}
		return false;
	}

	bool isPPT(PPTParser& ppt, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			ppt.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			ppt.setLogStream(*m_log_stream);
		bool is_ppt = ppt.isPPT();
		if (ppt.error())
		{
			error = true;
			return false;
		}
		if (is_ppt)
		{
			parser_type = PARSER_PPT;
			return true;
		}
		return false;
	}

	bool isHTML(HTMLParser& html, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			html.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			html.setLogStream(*m_log_stream);
		bool is_html = html.isHTML();
		if (html.error())
		{
			error = true;
			return false;
		}
		if (is_html)
		{
			parser_type = PARSER_HTML;
			return true;
		}
		return false;
	}

	bool isIWork(IWorkParser& iwork, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			iwork.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			iwork.setLogStream(*m_log_stream);
		bool is_iwork = iwork.isIWork();
		if (iwork.error())
		{
			error = true;
			return false;
		}
		if (is_iwork)
		{
			parser_type = PARSER_IWORK;
			return true;
		}
		return false;
	}

	bool isXLSB(XLSBParser& xlsb, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			xlsb.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xlsb.setLogStream(*m_log_stream);
		bool is_xlsb = xlsb.isXLSB();
		if (xlsb.error())
		{
			error = true;
			return false;
		}
		if (is_xlsb)
		{
			parser_type = PARSER_XLSB;
			return true;
		}
		return false;
	}

	bool isPDF(PDFParser& pdf, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			pdf.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			pdf.setLogStream(*m_log_stream);
		bool is_pdf = pdf.isPDF();
		if (pdf.error())
		{
			error = true;
			return false;
		}
		if (is_pdf)
		{
			parser_type = PARSER_PDF;
			return true;
		}
		return false;
	}

	bool isEML(EMLParser& eml, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			eml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			eml.setLogStream(*m_log_stream);
		bool is_eml = eml.isEML();
		if (eml.error())
		{
			error = true;
			return false;
		}
		if (is_eml)
		{
			parser_type = PARSER_EML;
			return true;
		}
		return false;
	}

	bool isODFXML(ODFXMLParser& odfxml, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			odfxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			odfxml.setLogStream(*m_log_stream);
		bool is_odfxml = odfxml.isODFXML();
		if (odfxml.error())
		{
			error = true;
			return false;
		}
		if (is_odfxml)
		{
			parser_type = PARSER_ODFXML;
			return true;
		}
		return false;
	}

	bool isOFD(OFDParser& ofd, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			ofd.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			ofd.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			ofd.setManageXmlParser(false);
		if (m_has_password)
			ofd.setPassword(m_password);
		bool is_ofd = ofd.isOFD();
		if (ofd.error())
		{
			error = true;
			return false;
		}
		if (is_ofd)
		{
			parser_type = PARSER_OFD;
			return true;
		}
		return false;
	}

	bool isUOF(UOFParser& uof, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			uof.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			uof.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			uof.setManageXmlParser(false);
		if (m_has_password)
			uof.setPassword(m_password);
		bool is_uof = uof.isUOF();
		if (uof.error())
		{
			error = true;
			return false;
		}
		if (is_uof)
		{
			parser_type = PARSER_UOF;
			return true;
		}
		return false;
	}

	bool isXPS(XPSParser& xps, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			xps.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xps.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			xps.setManageXmlParser(false);
		if (m_has_password)
			xps.setPassword(m_password);
		bool is_xps = xps.isXPS();
		if (xps.error())
		{
			error = true;
			return false;
		}
		if (is_xps)
		{
			parser_type = PARSER_XPS;
			return true;
		}
		return false;
	}

	bool isOfficeXML(OfficeXMLParser& oxml, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			oxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			oxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			oxml.setManageXmlParser(false);
		bool is_oxml = oxml.isOfficeXML();
		if (oxml.error())
		{
			error = true;
			return false;
		}
		if (is_oxml)
		{
			parser_type = PARSER_OFFICEXML;
			return true;
		}
		return false;
	}

	bool isCEBX(CEBXParser& cebx, bool& error, ParserType& parser_type)
	{
		if (m_verbose_logging)
			cebx.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			cebx.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			cebx.setManageXmlParser(false);
		if (m_has_password)
			cebx.setPassword(m_password);
		bool is_cebx = cebx.isCEBX();
		if (cebx.error())
		{
			error = true;
			return false;
		}
		if (is_cebx)
		{
			parser_type = PARSER_CEBX;
			return true;
		}
		return false;
	}

	bool parseOFD(OFDParser& ofd, std::string& text)
	{
		if (m_verbose_logging)
			ofd.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			ofd.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			ofd.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			ofd.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			ofd.setPassword(m_password);
		*m_log_stream << "Using OFD parser.\n";
		text = ofd.plainText(m_xml_parse_mode, m_formatting_style);
		if (ofd.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		ofd.getLinks(m_links);
		return ofd.error();
	}

	bool parseXPS(XPSParser& xps, std::string& text)
	{
		if (m_verbose_logging)
			xps.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xps.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			xps.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			xps.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			xps.setPassword(m_password);
		*m_log_stream << "Using XPS parser.\n";
		text = xps.plainText(m_xml_parse_mode, m_formatting_style);
		if (xps.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		xps.getLinks(m_links);
		return xps.error();
	}

	bool parseOfficeXML(OfficeXMLParser& oxml, std::string& text)
	{
		if (m_verbose_logging)
			oxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			oxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			oxml.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			oxml.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			oxml.setPassword(m_password);
		*m_log_stream << "Using OfficeXML parser.\n";
		text = oxml.plainText(m_xml_parse_mode, m_formatting_style);
		if (oxml.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		oxml.getLinks(m_links);
		return oxml.error();
	}

	bool parseCEBX(CEBXParser& cebx, std::string& text)
	{
		if (m_verbose_logging)
			cebx.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			cebx.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			cebx.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			cebx.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			cebx.setPassword(m_password);
		*m_log_stream << "Using CEBX parser.\n";
		text = cebx.plainText(m_xml_parse_mode, m_formatting_style);
		if (cebx.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		cebx.getLinks(m_links);
		return cebx.error();
	}

	bool parseUOF(UOFParser& uof, std::string& text)
	{
		if (m_verbose_logging)
			uof.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			uof.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			uof.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			uof.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			uof.setPassword(m_password);
		*m_log_stream << "Using UOF parser.\n";
		text = uof.plainText(m_xml_parse_mode, m_formatting_style);
		if (uof.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		uof.getLinks(m_links);
		return uof.error();
	}

	bool parseRTF(RTFParser& rtf, std::string& text)
	{
		if (m_verbose_logging)
			rtf.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			rtf.setLogStream(*m_log_stream);
		if (m_image_callback && m_formatting_style.parse_document_images)
			rtf.setImageParserCallback(m_image_callback, m_image_user_data);
		*m_log_stream << "Using RTF parser.\n";
		text = rtf.plainText(m_formatting_style);
		m_links.clear();
		rtf.getLinks(m_links);
		return rtf.error();
	}

	bool parseODFOOXML(ODFOOXMLParser& odfooxml, std::string& text)
	{
		if (m_verbose_logging)
			odfooxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			odfooxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			odfooxml.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			odfooxml.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			odfooxml.setPassword(m_password);
		*m_log_stream << "Using ODF/OOXML parser.\n";
		text = odfooxml.plainText(m_xml_parse_mode, m_formatting_style);
		if (odfooxml.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		odfooxml.getLinks(m_links);
		return odfooxml.error();
	}

	bool parseXLS(XLSParser& xls, std::string& text)
	{
		if (m_verbose_logging)
			xls.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xls.setLogStream(*m_log_stream);
		if (m_image_callback && m_formatting_style.parse_document_images)
			xls.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			xls.setPassword(m_password);
		*m_log_stream << "Using XLS parser.\n";
		text = xls.plainText(m_formatting_style);
		if (xls.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		xls.getLinks(m_links);
		return xls.error();
	}

	bool parseDOC(DOCParser& doc, std::string& text)
	{
		if (m_verbose_logging)
			doc.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			doc.setLogStream(*m_log_stream);
		*m_log_stream << "Using DOC parser.\n";
		if (m_image_callback && m_formatting_style.parse_document_images)
			doc.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			doc.setPassword(m_password);
		text = doc.plainText(m_formatting_style);
		if (doc.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		doc.getLinks(m_links);
		return doc.error();
	}

	bool parsePPT(PPTParser& ppt, std::string& text)
	{
		if (m_verbose_logging)
			ppt.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			ppt.setLogStream(*m_log_stream);
		if (m_image_callback && m_formatting_style.parse_document_images)
			ppt.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			ppt.setPassword(m_password);
		*m_log_stream << "Using PPT parser.\n";
		text = ppt.plainText(m_formatting_style);
		if (ppt.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		ppt.getLinks(m_links);
		return ppt.error();
	}

	bool parseHTML(HTMLParser& html, std::string& text, const std::string& active_source_path)
	{
		if (m_verbose_logging)
			html.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			html.setLogStream(*m_log_stream);
		*m_log_stream << "Using HTML parser.\n";
		text = html.plainText(m_formatting_style);
		m_links.clear();
		html.getLinks(m_links);
		if (!html.error() && m_formatting_style.parse_embedded_files && !active_source_path.empty())
		{
			std::vector<std::string> ole_hrefs;
			html.getOleDataHrefs(ole_hrefs);
			if (!ole_hrefs.empty())
			{
				EmbeddedExtractionContext ctx = buildEmbeddedContext();
				EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
				EmbeddedExtractionContext& active_ctx = tls_scope.context();
				if (active_ctx.depth < active_ctx.max_depth)
				{
					std::set<std::string> seen_rels;
					for (size_t i = 0; i < ole_hrefs.size() && active_ctx.extracted_count < active_ctx.max_count; ++i)
					{
						std::string norm_rel;
						std::string full_path;
						if (!resolveSafeCompanionPath(active_source_path, ole_hrefs[i], norm_rel, full_path))
						{
							if (m_verbose_logging)
								*m_log_stream << "Skipping unsafe companion OLE path: " << ole_hrefs[i] << "\n";
							continue;
						}
						if (!seen_rels.insert(norm_rel).second)
							continue;
						std::string mso_bytes;
						if (!readBoundedBinaryFile(full_path, active_ctx.max_bytes, mso_bytes))
							continue;
						std::string mso_text;
						if (extractFromMsoBuffer(
								reinterpret_cast<const unsigned char*>(mso_bytes.data()),
								mso_bytes.size(),
								norm_rel,
								active_ctx,
								mso_text))
						{
							appendEmbeddedSeparator(text, mso_text);
						}
					}
				}
			}
		}
		return html.error();
	}

	bool parseIWork(IWorkParser& iwork, std::string& text)
	{
		if (m_verbose_logging)
			iwork.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			iwork.setLogStream(*m_log_stream);
		*m_log_stream << "Using iWork parser.\n";
		text = iwork.plainText(m_formatting_style);
		if (iwork.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		iwork.getLinks(m_links);
		return iwork.error();
	}

	bool parseXLSB(XLSBParser& xlsb, std::string& text)
	{
		if (m_verbose_logging)
			xlsb.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xlsb.setLogStream(*m_log_stream);
		if (m_has_password)
			xlsb.setPassword(m_password);
		*m_log_stream << "Using XLSB parser.\n";
		text = xlsb.plainText(m_formatting_style);
		if (xlsb.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		xlsb.getLinks(m_links);
		return xlsb.error();
	}

	bool parsePDF(PDFParser& pdf, std::string& text)
	{
		if (m_verbose_logging)
			pdf.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			pdf.setLogStream(*m_log_stream);
		if (m_image_callback && m_formatting_style.parse_document_images)
			pdf.setImageParserCallback(m_image_callback, m_image_user_data);
		if (m_has_password)
			pdf.setPassword(m_password);
		*m_log_stream << "Using PDF parser.\n";
		text = pdf.plainText(m_formatting_style);
		if (pdf.encrypted())
			m_is_encrypted = true;
		m_links.clear();
		pdf.getLinks(m_links);
		if (!pdf.error() && m_formatting_style.parse_embedded_files &&
		    m_formatting_style.collect_embedded_attachments != EMBEDDED_ATTACHMENTS_OFF)
		{
			std::vector<Attachment> pdf_atts;
			pdf.getAttachments(pdf_atts);
			if (!pdf_atts.empty())
			{
				EmbeddedExtractionContext* active = EmbeddedExtractionContext::current();
				std::vector<Attachment>& dst = (active && active->attachments) ? *active->attachments : m_attachments;
				const size_t base_depth = active ? static_cast<size_t>(active->depth + 1) : 1u;
				const std::string pdf_src = (active && !active->source_path.empty())
					? (active->source_path + " -> pdf/EmbeddedFiles")
					: std::string("pdf/EmbeddedFiles");
				for (size_t i = 0; i < pdf_atts.size() && dst.size() < kMaxCollectedAttachments; ++i)
				{
					Attachment& a = pdf_atts[i];
					const bool parsed = a.hasField("parsed_as_text") &&
					                    std::string(a.getField("parsed_as_text").getString()) == "1";
					if (m_formatting_style.collect_embedded_attachments == EMBEDDED_ATTACHMENTS_UNPARSED_ONLY && parsed)
						continue;
					const unsigned char* bytes = reinterpret_cast<const unsigned char*>(a.binaryContent());
					const size_t sz = a.binaryContentSize();
					std::string cat = parsed ? "document" : "binary";
					if (!parsed && a.filename())
					{
						ParserType pt = m_interf->parserTypeByFileExtension(a.filename());
						if (pt == PARSER_ARCHIVE)
							cat = "archive";
						else if (pt == PARSER_IMAGE)
							cat = "image";
					}
					enrichAttachmentMetadata(a, bytes, sz, cat, pdf_src, "", base_depth, parsed, false);
					dst.push_back(a);
				}
			}
		}
		return pdf.error();
	}

	bool parseTXT(TXTParser& txt, std::string& text)
	{
		if (m_verbose_logging)
			txt.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			txt.setLogStream(*m_log_stream);
		*m_log_stream << "Using TXT parser.\n";
		text = txt.plainText();
		m_links.clear();
		return txt.error();
	}

	bool parseEML(EMLParser& eml, std::string& text)
	{
		if (m_verbose_logging)
			eml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			eml.setLogStream(*m_log_stream);
		*m_log_stream << "Using EML parser.\n";
		text = eml.plainText(m_formatting_style);
		m_links.clear();
		eml.getLinks(m_links);
		std::vector<Attachment> eml_attachments;
		eml.getAttachments(eml_attachments);
		std::vector<bool> eml_att_parsed(eml_attachments.size(), false);
		if (!eml.error() && m_formatting_style.parse_embedded_files && !eml_attachments.empty())
		{
			EmbeddedExtractionContext ctx = buildEmbeddedContext();
			EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
			EmbeddedExtractionContext& active_ctx = tls_scope.context();
			if (active_ctx.depth < active_ctx.max_depth)
			{
				for (size_t i = 0; i < eml_attachments.size() && active_ctx.extracted_count < active_ctx.max_count; ++i)
				{
					const Attachment& att = eml_attachments[i];
					const char* raw_buf = att.binaryContent();
					size_t bsize = att.binaryContentSize();
					if (!raw_buf || bsize == 0 || bsize > active_ctx.max_bytes)
						continue;
					std::string fname = att.filename() ? att.filename() : "";
					std::string ctype = att.hasField("Content-Type")
						? toLowerAsciiStr(att.getField("Content-Type").getString())
						: "";
					std::string cdisp = att.hasField("Content-Disposition")
						? toLowerAsciiStr(att.getField("Content-Disposition").getString())
						: "";
					size_t semi = cdisp.find(';');
					std::string disp_type = (semi == std::string::npos) ? cdisp : cdisp.substr(0, semi);
					size_t disp_start = disp_type.find_first_not_of(" \t\r\n");
					disp_type = (disp_start == std::string::npos) ? std::string() : disp_type.substr(disp_start);
					size_t disp_end = disp_type.find_last_not_of(" \t\r\n");
					if (disp_end != std::string::npos)
						disp_type.resize(disp_end + 1);
					if (endsWithIgnoreCase(fname, ".thmx") || ctype.find("officetheme") != std::string::npos)
						continue;
					const unsigned char* bytes = reinterpret_cast<const unsigned char*>(raw_buf);
					bool is_mso = endsWithIgnoreCase(fname, ".mso") ||
					              ctype.find("application/x-mso") != std::string::npos ||
					              ctype.find("application/mso") != std::string::npos ||
					              (bsize >= 10 && std::memcmp(bytes, "ActiveMime", 10) == 0);
					bool is_explicit_attachment = (disp_type == "attachment");
					std::string att_text;
					if (is_mso)
					{
						if (extractFromMsoBuffer(bytes, bsize, fname, active_ctx, att_text))
						{
							appendEmbeddedSeparator(text, att_text);
							if (!att_text.empty())
								eml_att_parsed[i] = true;
						}
					}
					else if (!is_explicit_attachment)
					{
						if (extractFromEmbeddedContainerBuffer(bytes, bsize, fname, active_ctx, att_text))
						{
							appendEmbeddedSeparator(text, att_text);
							if (!att_text.empty())
								eml_att_parsed[i] = true;
						}
					}
				}
			}
		}
		//try to get additional metadata
		for (size_t i = 0; i < eml_attachments.size(); ++i)
		{
			Metadata metadata;
			if (m_interf->extractMetadata(eml_attachments[i].binaryContent(), eml_attachments[i].binaryContentSize(), metadata))
			{
				if (metadata.authorType() != Metadata::NONE)
					eml_attachments[i].addField("author", Variant(metadata.author()));
				if (metadata.creationDateType() != Metadata::NONE)
					eml_attachments[i].addField("creation date", metadata.creationDate());
				if (metadata.lastModificationDateType() != Metadata::NONE)
					eml_attachments[i].addField("last modification date", metadata.lastModificationDate());
				if (metadata.lastModifiedByType() != Metadata::NONE)
					eml_attachments[i].addField("last modified by", Variant(metadata.lastModifiedBy()));
				if (metadata.pageCountType() != Metadata::NONE)
					eml_attachments[i].addField("page count", (size_t)metadata.pageCount());
				if (metadata.wordCountType() != Metadata::NONE)
					eml_attachments[i].addField("word count", (size_t)metadata.wordCount());
			}
		}
		if (m_formatting_style.collect_embedded_attachments != EMBEDDED_ATTACHMENTS_OFF)
		{
			EmbeddedExtractionContext* active = EmbeddedExtractionContext::current();
			const size_t base_depth = active ? static_cast<size_t>(active->depth + 1) : 1u;
			std::vector<Attachment> collected_eml;
			for (size_t i = 0; i < eml_attachments.size() && collected_eml.size() < kMaxCollectedAttachments; ++i)
			{
				if (m_formatting_style.collect_embedded_attachments == EMBEDDED_ATTACHMENTS_UNPARSED_ONLY &&
				    eml_att_parsed[i])
					continue;
				const unsigned char* bytes = reinterpret_cast<const unsigned char*>(eml_attachments[i].binaryContent());
				const size_t sz = eml_attachments[i].binaryContentSize();
				const std::string src = eml_attachments[i].filename()
					? (std::string("eml/") + eml_attachments[i].filename())
					: std::string("eml");
				enrichAttachmentMetadata(
					eml_attachments[i], bytes, sz, "eml", src, "", base_depth, eml_att_parsed[i], false);
				collected_eml.push_back(eml_attachments[i]);
			}
			if (active && active->attachments && active->attachments != &m_attachments)
			{
				for (size_t i = 0; i < collected_eml.size() && active->attachments->size() < kMaxCollectedAttachments; ++i)
					active->attachments->push_back(collected_eml[i]);
				return eml.error();
			}
			for (size_t i = 0; i < m_attachments.size() && collected_eml.size() < kMaxCollectedAttachments; ++i)
				collected_eml.push_back(m_attachments[i]);
			m_attachments.swap(collected_eml);
			return eml.error();
		}
		m_attachments.swap(eml_attachments);
		return eml.error();
	}

	bool parseODFXML(ODFXMLParser& odfxml, std::string& text)
	{
		if (m_verbose_logging)
			odfxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			odfxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			odfxml.setManageXmlParser(false);
		if (m_image_callback && m_formatting_style.parse_document_images)
			odfxml.setImageParserCallback(m_image_callback, m_image_user_data);
		*m_log_stream << "Using ODFXML parser.\n";
		text = odfxml.plainText(m_xml_parse_mode, m_formatting_style);
		m_links.clear();
		odfxml.getLinks(m_links);
		return odfxml.error();
	}

	bool parseRTFMetadata(RTFParser& rtf, Metadata& metadata)
	{
		if (m_verbose_logging)
			rtf.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			rtf.setLogStream(*m_log_stream);
		*m_log_stream << "Using RTF parser.\n";
		metadata = rtf.metaData();
		return rtf.error();
	}

	bool parseODFOOXMLMetadata(ODFOOXMLParser& odfooxml, Metadata& metadata)
	{
		if (m_verbose_logging)
			odfooxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			odfooxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			odfooxml.setManageXmlParser(false);
		if (m_has_password)
			odfooxml.setPassword(m_password);
		*m_log_stream << "Using ODF/OOXML parser.\n";
		metadata = odfooxml.metaData();
		if (odfooxml.encrypted())
			m_is_encrypted = true;
		return odfooxml.error();
	}

	bool parseXLSMetadata(XLSParser& xls, Metadata& metadata)
	{
		if (m_verbose_logging)
			xls.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xls.setLogStream(*m_log_stream);
		*m_log_stream << "Using XLS parser.\n";
		metadata = xls.metaData();
		if (xls.encrypted())
			m_is_encrypted = true;
		return xls.error();
	}

	bool parseDOCMetadata(DOCParser& doc, Metadata& metadata)
	{
		if (m_verbose_logging)
			doc.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			doc.setLogStream(*m_log_stream);
		*m_log_stream << "Using DOC parser.\n";
		metadata = doc.metaData();
		if (doc.encrypted())
			m_is_encrypted = true;
		return doc.error();
	}

	bool parsePPTMetadata(PPTParser& ppt, Metadata& metadata)
	{
		if (m_verbose_logging)
			ppt.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			ppt.setLogStream(*m_log_stream);
		*m_log_stream << "Using PPT parser.\n";
		metadata = ppt.metaData();
		if (ppt.encrypted())
			m_is_encrypted = true;
		return ppt.error();
	}

	bool parseHTMLMetadata(HTMLParser& html, Metadata& metadata)
	{
		if (m_verbose_logging)
			html.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			html.setLogStream(*m_log_stream);
		*m_log_stream << "Using HTML parser.\n";
		metadata = html.metaData();
		return html.error();
	}

	bool parseIWorkMetadata(IWorkParser& iwork, Metadata& metadata)
	{
		if (m_verbose_logging)
			iwork.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			iwork.setLogStream(*m_log_stream);
		*m_log_stream << "Using IWork parser.\n";
		metadata = iwork.metaData();
		if (iwork.encrypted())
			m_is_encrypted = true;
		return iwork.error();
	}

	bool parseXLSBMetadata(XLSBParser& xlsb, Metadata& metadata)
	{
		if (m_verbose_logging)
			xlsb.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xlsb.setLogStream(*m_log_stream);
		if (m_has_password)
			xlsb.setPassword(m_password);
		*m_log_stream << "Using XLSB parser.\n";
		metadata = xlsb.metaData();
		if (xlsb.encrypted())
			m_is_encrypted = true;
		return xlsb.error();
	}

	bool parsePDFMetadata(PDFParser& pdf, Metadata& metadata)
	{
		if (m_verbose_logging)
			pdf.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			pdf.setLogStream(*m_log_stream);
		*m_log_stream << "Using PDF parser.\n";
		metadata = pdf.metaData();
		if (pdf.encrypted())
			m_is_encrypted = true;
		return pdf.error();
	}

	bool parseEMLMetadata(EMLParser& eml, Metadata& metadata)
	{
		if (m_verbose_logging)
			eml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			eml.setLogStream(*m_log_stream);
		*m_log_stream << "Using EML parser.\n";
		metadata = eml.metaData();
		return eml.error();
	}

	bool parseODFXMLMetadata(ODFXMLParser& odfxml, Metadata& metadata)
	{
		if (m_verbose_logging)
			odfxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			odfxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			odfxml.setManageXmlParser(false);
		*m_log_stream << "Using ODFXML parser.\n";
		metadata = odfxml.metaData();
		return odfxml.error();
	}

	bool parseOFDMetadata(OFDParser& ofd, Metadata& metadata)
	{
		if (m_verbose_logging)
			ofd.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			ofd.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			ofd.setManageXmlParser(false);
		if (m_has_password)
			ofd.setPassword(m_password);
		*m_log_stream << "Using OFD parser.\n";
		metadata = ofd.metaData();
		if (ofd.encrypted())
			m_is_encrypted = true;
		return ofd.error();
	}

	bool parseUOFMetadata(UOFParser& uof, Metadata& metadata)
	{
		if (m_verbose_logging)
			uof.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			uof.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			uof.setManageXmlParser(false);
		if (m_has_password)
			uof.setPassword(m_password);
		*m_log_stream << "Using UOF parser.\n";
		metadata = uof.metaData();
		if (uof.encrypted())
			m_is_encrypted = true;
		return uof.error();
	}

	bool parseXPSMetadata(XPSParser& xps, Metadata& metadata)
	{
		if (m_verbose_logging)
			xps.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			xps.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			xps.setManageXmlParser(false);
		if (m_has_password)
			xps.setPassword(m_password);
		*m_log_stream << "Using XPS parser.\n";
		metadata = xps.metaData();
		if (xps.encrypted())
			m_is_encrypted = true;
		return xps.error();
	}

	bool parseOfficeXMLMetadata(OfficeXMLParser& oxml, Metadata& metadata)
	{
		if (m_verbose_logging)
			oxml.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			oxml.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			oxml.setManageXmlParser(false);
		if (m_has_password)
			oxml.setPassword(m_password);
		*m_log_stream << "Using OfficeXML parser.\n";
		metadata = oxml.metaData();
		if (oxml.encrypted())
			m_is_encrypted = true;
		return oxml.error();
	}

	bool parseCEBXMetadata(CEBXParser& cebx, Metadata& metadata)
	{
		if (m_verbose_logging)
			cebx.setVerboseLogging(true);
		if (m_log_stream != &std::cerr)
			cebx.setLogStream(*m_log_stream);
		if (!m_manage_xml_parser)
			cebx.setManageXmlParser(false);
		if (m_has_password)
			cebx.setPassword(m_password);
		*m_log_stream << "Using CEBX parser.\n";
		metadata = cebx.metaData();
		if (cebx.encrypted())
			m_is_encrypted = true;
		return cebx.error();
	}

	bool detectByContent(const std::string* file_name,
	                     const char* buffer,
	                     size_t size,
	                     ParserType& parser_type,
	                     std::unique_ptr<ODFOOXMLParser>* out_ooxml);

	template <typename ParserT>
	static bool checkEncryptedBySource(const std::string* file_name, const char* buffer, size_t size)
	{
		if (file_name != NULL)
		{
			ParserT parser(*file_name);
			return parser.isEncryptedFile();
		}
		ParserT parser(buffer, size);
		return parser.isEncryptedFile();
	}

	bool probeCommon(const std::string* file_name,
	                 const char* buffer,
	                 size_t size,
	                 ParserType& parser_type,
	                 bool& is_encrypted)
	{
		parser_type = PARSER_AUTO;
		is_encrypted = false;
		if (file_name == NULL && (buffer == NULL || size == 0))
			return false;
		std::unique_ptr<ODFOOXMLParser> probed_ooxml;
		if (!detectByContent(file_name, buffer, size, parser_type, &probed_ooxml))
			return false;

		switch (parser_type)
		{
			case PARSER_ODF_OOXML:
				is_encrypted = probed_ooxml ? probed_ooxml->encrypted() : false;
				break;
			case PARSER_XLSB:
			{
				std::string unused_zip;
				std::string empty_name;
				is_encrypted = (try_decrypt_offcrypto_source(file_name ? *file_name : empty_name,
				                                             buffer, size, unused_zip, NULL) == OFFCRYPTO_NEEDS_PASSWORD);
				break;
			}
			case PARSER_DOC:
			case PARSER_PPT:
			{
				std::unique_ptr<ThreadSafeOLEStorage> storage(
					file_name ? new ThreadSafeOLEStorage(*file_name)
					          : new ThreadSafeOLEStorage(buffer, size));
				is_encrypted = storage->isValid() &&
					(parser_type == PARSER_DOC ? is_encrypted_doc_ole(*storage) : is_encrypted_ppt_ole(*storage));
				break;
			}
			case PARSER_XLS:
				is_encrypted = checkEncryptedBySource<XLSParser>(file_name, buffer, size);
				break;
			case PARSER_PDF:
				is_encrypted = checkEncryptedBySource<PDFParser>(file_name, buffer, size);
				break;
			case PARSER_OFD:
				is_encrypted = checkEncryptedBySource<OFDParser>(file_name, buffer, size);
				break;
			case PARSER_UOF:
				is_encrypted = checkEncryptedBySource<UOFParser>(file_name, buffer, size);
				break;
			case PARSER_XPS:
				is_encrypted = checkEncryptedBySource<XPSParser>(file_name, buffer, size);
				break;
			case PARSER_CEBX:
				is_encrypted = checkEncryptedBySource<CEBXParser>(file_name, buffer, size);
				break;
			default:
				is_encrypted = false;
				break;
		}
		return true;
	}
};

PlainTextExtractor::PlainTextExtractor(ParserType parser_type)
{
	impl = new Implementation();
	impl->m_interf = this;
	impl->m_parser_type = parser_type;
	impl->m_formatting_style.table_style = TABLE_STYLE_TABLE_LOOK;
	impl->m_formatting_style.list_style.setPrefix(" * ");
	impl->m_formatting_style.url_style = URL_STYLE_UNDERSCORED;
	impl->m_formatting_style.parse_embedded_files = true;
	impl->m_parse_embedded_override = false;
	impl->m_formatting_style.parse_document_images = false;
	impl->m_parse_doc_images_override = false;
	impl->m_formatting_style.collect_embedded_attachments = EMBEDDED_ATTACHMENTS_OFF;
	impl->m_collect_embedded_override = false;
	impl->m_xml_parse_mode = PARSE_XML;
	impl->m_verbose_logging = false;
	impl->m_log_stream = &std::cerr;
	impl->m_manage_xml_parser = true;
	impl->m_image_callback = NULL;
	impl->m_image_user_data = NULL;
	impl->m_archive_callback = NULL;
	impl->m_archive_user_data = NULL;
	impl->m_is_encrypted = false;
	impl->m_has_password = false;
	impl->m_password_callback = NULL;
	impl->m_password_user_data = NULL;
	impl->m_probed_odfooxml = NULL;
}

PlainTextExtractor::~PlainTextExtractor()
{
	Implementation::secureZeroString(impl->m_password);
	delete impl;
}

void PlainTextExtractor::setImageParserCallback(ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void PlainTextExtractor::setArchiveParserCallback(ArchiveParserCallback callback, void* user_data)
{
	impl->m_archive_callback = callback;
	impl->m_archive_user_data = user_data;
}

void PlainTextExtractor::setParseEmbeddedFiles(bool parse_embedded)
{
	impl->m_formatting_style.parse_embedded_files = parse_embedded;
	impl->m_parse_embedded_override = true;
}

void PlainTextExtractor::setParseDocumentImages(bool parse_images)
{
	impl->m_formatting_style.parse_document_images = parse_images;
	impl->m_parse_doc_images_override = true;
}

void PlainTextExtractor::setCollectEmbeddedAttachments(int mode)
{
	if (mode == EMBEDDED_ATTACHMENTS_ALL || mode == EMBEDDED_ATTACHMENTS_UNPARSED_ONLY)
		impl->m_formatting_style.collect_embedded_attachments = mode;
	else
		impl->m_formatting_style.collect_embedded_attachments = EMBEDDED_ATTACHMENTS_OFF;
	impl->m_collect_embedded_override = true;
}

void PlainTextExtractor::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void PlainTextExtractor::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void PlainTextExtractor::setFormattingStyle(const FormattingStyle& style)
{
	bool prev_parse_embedded = impl->m_formatting_style.parse_embedded_files;
	bool prev_parse_doc_images = impl->m_formatting_style.parse_document_images;
	int prev_collect_embedded = impl->m_formatting_style.collect_embedded_attachments;
	impl->m_formatting_style = style;
	if (impl->m_parse_embedded_override)
		impl->m_formatting_style.parse_embedded_files = prev_parse_embedded;
	if (impl->m_parse_doc_images_override)
		impl->m_formatting_style.parse_document_images = prev_parse_doc_images;
	if (impl->m_collect_embedded_override)
		impl->m_formatting_style.collect_embedded_attachments = prev_collect_embedded;
}

void PlainTextExtractor::setXmlParseMode(XmlParseMode mode)
{
	impl->m_xml_parse_mode = mode;
}

void PlainTextExtractor::setManageXmlParser(bool manage)
{
	impl->m_manage_xml_parser = manage;
}

void PlainTextExtractor::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

void PlainTextExtractor::setPasswordCallback(PasswordCallback callback, void* user_data)
{
	impl->m_password_callback = callback;
	impl->m_password_user_data = user_data;
}

void PlainTextExtractor::setSourcePathHint(const std::string& path)
{
	impl->m_source_path_hint = path;
}

bool PlainTextExtractor::probeFile(const std::string& file_name, ParserType& parser_type, bool& is_encrypted)
{
	return impl->probeCommon(&file_name, NULL, 0, parser_type, is_encrypted);
}

bool PlainTextExtractor::probeBuffer(const char* buffer, size_t size, ParserType& parser_type, bool& is_encrypted)
{
	return impl->probeCommon(NULL, buffer, size, parser_type, is_encrypted);
}

PlainTextExtractor::ParserType PlainTextExtractor::parserTypeByFileExtension(const std::string& file_name)
{
	ParserType parser_type = PARSER_AUTO;
	const size_t slash_pos = file_name.find_last_of("/\\");
	const size_t dot_pos = file_name.find_last_of('.');
	if (dot_pos == std::string::npos || (slash_pos != std::string::npos && dot_pos < slash_pos) ||
	    dot_pos + 1 >= file_name.size())
		return parser_type;
	std::string ext = file_name.substr(dot_pos + 1);
	std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
	if (ext == "rtf")
		parser_type = PARSER_RTF;
	else if (ext == "odt" || ext == "ods" || ext == "odp" || ext == "odg" || ext == "docx" || ext == "xlsx" || ext == "pptx" || ext == "ppsx")
		parser_type = PARSER_ODF_OOXML;
	else if (ext == "xls")
		parser_type = PARSER_XLS;
	else if (ext == "xlsb")
		parser_type = PARSER_XLSB;
	else if (ext == "doc")
		parser_type = PARSER_DOC;
	else if (ext == "ppt" || ext == "pps")
		parser_type = PARSER_PPT;
	else if (ext == "htm" || ext =="html")
		parser_type = PARSER_HTML;
	else if (ext == "pages" || ext == "key" || ext == "numbers")
		parser_type = PARSER_IWORK;
	else if (ext == "pdf")
		parser_type = PARSER_PDF;
	else if (ext == "txt" || ext == "text")
		parser_type = PARSER_TXT;
	else if (ext == "eml" || ext == "mhtml" || ext == "mht")
		parser_type = PARSER_EML;
	else if (ext == "fodp" || ext == "fodt" || ext == "fods" || ext == "fodg")
		parser_type = PARSER_ODFXML;
	else if (ext == "ofd")
		parser_type = PARSER_OFD;
	else if (ext == "xps" || ext == "oxps")
		parser_type = PARSER_XPS;
	else if (ext == "cebx")
		parser_type = PARSER_CEBX;
	else if (ext == "uof" || ext == "uot" || ext == "uos" || ext == "uop" ||
	         ext == "uott" || ext == "uost" || ext == "uopt")
		parser_type = PARSER_UOF;
	else if (ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "webp" ||
	         ext == "bmp" || ext == "dib" || ext == "tiff" || ext == "tif" ||
	         ext == "jfif" || ext == "pnm" || ext == "ppm" || ext == "pgm" ||
	         ext == "pbm" || ext == "gif" || ext == "fit" || ext == "fits" ||
	         ext == "pix" || ext == "jp2" || ext == "j2k" || ext == "jpx" ||
	         ext == "jpc")
		parser_type = PARSER_IMAGE;
	else if (ext == "zip" || ext == "tar" || ext == "gz" || ext == "tgz" ||
	         ext == "7z" || ext == "rar" || ext == "bz2" || ext == "tbz2" ||
	         ext == "bz" || ext == "tbz" || ext == "xz" || ext == "txz" ||
	         ext == "lzma" || ext == "tzma" || ext == "lz" || ext == "tlz" ||
	         ext == "z" || ext == "iso" || ext == "jar" || ext == "war" ||
	         ext == "ear" || ext == "a" || ext == "ar")
		parser_type = PARSER_ARCHIVE;
	return parser_type;
}

PlainTextExtractor::ParserType PlainTextExtractor::parserTypeByFileExtension(const char* file_name)
{
	return parserTypeByFileExtension(std::string(file_name));
}

static bool isHeaderlessDibBytes(const unsigned char* b, size_t size)
{
	if (size < 40)
		return false;
	const auto read_u16_le = [](const unsigned char* p) -> uint16_t {
		return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U);
	};
	const auto read_u32_le = [](const unsigned char* p) -> uint32_t {
		return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
		       (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
	};
	const uint32_t bi_size = read_u32_le(b);
	if (bi_size != 40 && bi_size != 52 && bi_size != 56 && bi_size != 108 && bi_size != 124)
		return false;
	const int32_t width = static_cast<int32_t>(read_u32_le(b + 4));
	const int32_t height = static_cast<int32_t>(read_u32_le(b + 8));
	if (width <= 0 || width > 65536 || height == 0 || height == INT32_MIN || std::abs(height) > 65536)
		return false;
	const uint16_t planes = read_u16_le(b + 12);
	const uint16_t bpp = read_u16_le(b + 14);
	if (planes != 1 || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32))
		return false;
	const uint32_t comp = read_u32_le(b + 16);
	if (comp != 0 && comp != 1 && comp != 2 && comp != 3 && comp != 6)
		return false;
	const uint32_t clr_used = read_u32_le(b + 32);
	if (bpp <= 8 && clr_used > (1U << bpp))
		return false;
	if (bpp > 8 && clr_used > 256U)
		return false;
	return true;
}

static bool isImageBytes(const char* buffer, size_t size)
{
	if (size < 4)
		return false;
	const unsigned char* b = reinterpret_cast<const unsigned char*>(buffer);
	// PNG: 89 50 4E 47 0D 0A 1A 0A
	if (size >= 8 && b[0] == 0x89 && b[1] == 'P' && b[2] == 'N' && b[3] == 'G' &&
	    b[4] == 0x0D && b[5] == 0x0A && b[6] == 0x1A && b[7] == 0x0A)
		return true;
	// JPEG: FF D8 FF
	if (b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF)
		return true;
	// GIF: GIF87a or GIF89a
	if (size >= 6 && b[0] == 'G' && b[1] == 'I' && b[2] == 'F' && b[3] == '8' && (b[4] == '7' || b[4] == '9') && b[5] == 'a')
		return true;
	// BMP (and BM-wrapped DIB): BM
	if (b[0] == 'B' && b[1] == 'M')
		return true;
	// TIFF: II*\0 or MM\0*
	if ((b[0] == 'I' && b[1] == 'I' && b[2] == 0x2A && b[3] == 0x00) ||
	    (b[0] == 'M' && b[1] == 'M' && b[2] == 0x00 && b[3] == 0x2A))
		return true;
	// WEBP: RIFF .... WEBP
	if (size >= 12 && b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' &&
	    b[8] == 'W' && b[9] == 'E' && b[10] == 'B' && b[11] == 'P')
		return true;
	// Headerless DIB (BITMAPINFOHEADER / V4 / V5)
	if (isHeaderlessDibBytes(b, size))
		return true;
	// FITS: fixed 80-char ASCII header starting with "SIMPLE  ="
	if (size >= 9 && std::memcmp(b, "SIMPLE  =", 9) == 0)
		return true;
	// JPEG 2000 JP2 box container (00 00 00 0C 6A 50 20 20 0D 0A 87 0A) & raw J2K codestream (FF 4F FF 51)
	if (size >= 12 && b[0] == 0x00 && b[1] == 0x00 && b[2] == 0x00 && b[3] == 0x0C &&
	    b[4] == 0x6A && b[5] == 0x50 && b[6] == 0x20 && b[7] == 0x20 &&
	    b[8] == 0x0D && b[9] == 0x0A && b[10] == 0x87 && b[11] == 0x0A)
		return true;
	if (size >= 4 && b[0] == 0xFF && b[1] == 0x4F && b[2] == 0xFF && b[3] == 0x51)
		return true;
	return false;
}

static bool isArchiveBytes(const char* buffer, size_t size)
{
	if (size < 2)
		return false;
	const unsigned char* b = reinterpret_cast<const unsigned char*>(buffer);

	// GZIP: 1F 8B
	if (b[0] == 0x1F && b[1] == 0x8B)
		return true;

	// UNIX compress (.Z / .tar.Z): 1F 9D + valid LZW max-bits header (9..16)
	if (size >= 3 && b[0] == 0x1F && b[1] == 0x9D && (b[2] & 0x1Fu) >= 9u && (b[2] & 0x1Fu) <= 16u)
		return true;

	// BZIP2: 42 5A 68 ('BZh')
	if (size >= 3 && b[0] == 0x42 && b[1] == 0x5A && b[2] == 0x68)
		return true;

	// LZIP (.lz / .tlz / .tar.lz): 4C 5A 49 50 ('LZIP')
	if (size >= 5 && b[0] == 'L' && b[1] == 'Z' && b[2] == 'I' && b[3] == 'P')
		return true;

	// ZIP / JAR / WAR / EAR: 50 4B (PK\x03\x04 or PK\x05\x06 or PK\x07\x08)
	if (size >= 4 && b[0] == 0x50 && b[1] == 0x4B &&
	    ((b[2] == 0x03 && b[3] == 0x04) || (b[2] == 0x05 && b[3] == 0x06) || (b[2] == 0x07 && b[3] == 0x08)))
		return true;

	// UNIX ar archive (.a / .ar): "!<arch>\n"
	if (size >= 8 && std::memcmp(b, "!<arch>\n", 8) == 0)
		return true;

	// 7-Zip: 37 7A BC AF 27 1C
	if (size >= 6 && b[0] == 0x37 && b[1] == 0x7A && b[2] == 0xBC && b[3] == 0xAF && b[4] == 0x27 && b[5] == 0x1C)
		return true;

	// RAR: 52 61 72 21 1A 07
	if (size >= 7 && b[0] == 0x52 && b[1] == 0x61 && b[2] == 0x72 && b[3] == 0x21 && b[4] == 0x1A && b[5] == 0x07)
		return true;

	// XZ: FD 37 7A 58 5A 00
	if (size >= 6 && b[0] == 0xFD && b[1] == 0x37 && b[2] == 0x7A && b[3] == 0x58 && b[4] == 0x5A && b[5] == 0x00)
		return true;

	// TAR: "ustar" at offset 257
	if (size >= 262 && memcmp(buffer + 257, "ustar", 5) == 0)
		return true;

	// ISO 9660 primary/supplementary volume descriptor ("CD001" at offset 0x8001, type 0..2, version 1)
	if (size >= 0x8007u && static_cast<unsigned char>(b[0x8000u]) <= 0x02u &&
	    std::memcmp(b + 0x8001u, "CD001", 5) == 0 && b[0x8006u] == 0x01u)
		return true;

	// LZMA alone (.lzma / .tar.lzma / .tzma): props < 225, standard dictionary size >= 4096, range coder byte 0x00
	if (size >= 14 && b[0] < 225 && b[13] == 0x00)
	{
		const uint32_t dict_size = static_cast<uint32_t>(b[1]) | (static_cast<uint32_t>(b[2]) << 8U) |
		                           (static_cast<uint32_t>(b[3]) << 16U) | (static_cast<uint32_t>(b[4]) << 24U);
		const bool valid_dict =
		    (dict_size >= 4096U && dict_size <= (256U << 20U)) &&
		    (((dict_size & (dict_size - 1U)) == 0U) ||
		     ((dict_size % 3U) == 0U && (((dict_size / 3U) & ((dict_size / 3U) - 1U)) == 0U)));
		const uint64_t uncomp_size = static_cast<uint64_t>(b[5]) | (static_cast<uint64_t>(b[6]) << 8U) |
		                             (static_cast<uint64_t>(b[7]) << 16U) | (static_cast<uint64_t>(b[8]) << 24U) |
		                             (static_cast<uint64_t>(b[9]) << 32U) | (static_cast<uint64_t>(b[10]) << 40U) |
		                             (static_cast<uint64_t>(b[11]) << 48U) | (static_cast<uint64_t>(b[12]) << 56U);
		if (valid_dict && (uncomp_size == 0xFFFFFFFFFFFFFFFFULL || uncomp_size <= (4ULL << 30U)))
			return true;
	}

	return false;
}

static bool isArchiveStream(std::ifstream& file_stream, const char* file_hdr, size_t file_hdr_len)
{
	if (isArchiveBytes(file_hdr, file_hdr_len))
		return true;
	if (file_hdr_len == 512u && file_stream.is_open())
	{
		file_stream.clear();
		file_stream.seekg(0x8000, std::ios::beg);
		unsigned char desc[7] = {};
		file_stream.read(reinterpret_cast<char*>(desc), sizeof(desc));
		if (file_stream.gcount() == 7 && desc[0] <= 0x02u &&
		    std::memcmp(desc + 1, "CD001", 5) == 0 && desc[6] == 0x01u)
			return true;
	}
	return false;
}

static void logArchiveUnsupported(std::ostream& log_stream, bool metadata_mode)
{
	if (metadata_mode)
		log_stream << "Archive format detected (ZIP/TAR/GZ/7Z/RAR/BZ2/XZ/LZMA/LZIP/Z/AR/ISO). Archive metadata/content extraction is intentionally unsupported at this layer.\n";
	else
		log_stream << "Archive format detected (ZIP/TAR/GZ/7Z/RAR/BZ2/XZ/LZMA/LZIP/Z/AR/ISO). Archive extraction is intentionally unsupported at this layer; unpack archives externally.\n";
}

template <typename ParserT>
static std::unique_ptr<ParserT> makeProbeParser(const std::string* file_name, const char* buffer, size_t size)
{
	return std::unique_ptr<ParserT>(file_name ? new ParserT(*file_name) : new ParserT(buffer, size));
}

bool PlainTextExtractor::Implementation::detectByContent(const std::string* file_name,
                                                         const char* buffer,
                                                         size_t size,
                                                         ParserType& parser_type,
                                                         std::unique_ptr<ODFOOXMLParser>* out_ooxml)
{
	bool error = false;
	*m_log_stream << "Trying to detect document format by its content.\n";

	char file_hdr[512];
	size_t file_hdr_len = 0;
	std::ifstream probe_fs;
	bool probe_open = false;
	if (file_name)
	{
		probe_fs.open(file_name->c_str(), std::ios::binary);
		if (probe_fs)
		{
			probe_open = true;
			probe_fs.read(file_hdr, sizeof(file_hdr));
			file_hdr_len = static_cast<size_t>(probe_fs.gcount());
			if (isImageBytes(file_hdr, std::min<size_t>(file_hdr_len, 64)))
			{
				parser_type = PlainTextExtractor::PARSER_IMAGE;
				return true;
			}
		}
	}
	else if (isImageBytes(buffer, size))
	{
		parser_type = PlainTextExtractor::PARSER_IMAGE;
		return true;
	}

	// RTF signature ("{\rtf") is 5 bytes; avoid treating < 5 byte valid streams (e.g. 3-byte .Z) as read error
	const size_t avail_probe_bytes = file_name ? file_hdr_len : size;
	if ((file_name && !probe_open) || avail_probe_bytes >= 5u)
	{
		std::unique_ptr<RTFParser> p = makeProbeParser<RTFParser>(file_name, buffer, size);
		if (isRTF(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<CEBXParser> p = makeProbeParser<CEBXParser>(file_name, buffer, size);
		if (isCEBX(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<OFDParser> p = makeProbeParser<OFDParser>(file_name, buffer, size);
		if (isOFD(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<UOFParser> p = makeProbeParser<UOFParser>(file_name, buffer, size);
		if (isUOF(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<XPSParser> p = makeProbeParser<XPSParser>(file_name, buffer, size);
		if (isXPS(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<ODFOOXMLParser> p = makeProbeParser<ODFOOXMLParser>(file_name, buffer, size);
		if (isODFOOXML(*p, error, parser_type))
		{
			if (out_ooxml)
				*out_ooxml = std::move(p);
			return true;
		}
		if (error)
			return false;
	}
	{
		std::unique_ptr<XLSParser> p = makeProbeParser<XLSParser>(file_name, buffer, size);
		if (isXLS(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<DOCParser> p = makeProbeParser<DOCParser>(file_name, buffer, size);
		if (isDOC(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<PPTParser> p = makeProbeParser<PPTParser>(file_name, buffer, size);
		if (isPPT(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	//We have to check if file is EML before HTML, because HTML can be included inside EML.
	{
		std::unique_ptr<EMLParser> p = makeProbeParser<EMLParser>(file_name, buffer, size);
		if (isEML(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<HTMLParser> p = makeProbeParser<HTMLParser>(file_name, buffer, size);
		if (isHTML(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<IWorkParser> p = makeProbeParser<IWorkParser>(file_name, buffer, size);
		if (isIWork(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<XLSBParser> p = makeProbeParser<XLSBParser>(file_name, buffer, size);
		if (isXLSB(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<PDFParser> p = makeProbeParser<PDFParser>(file_name, buffer, size);
		if (isPDF(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<ODFXMLParser> p = makeProbeParser<ODFXMLParser>(file_name, buffer, size);
		if (isODFXML(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}
	{
		std::unique_ptr<OfficeXMLParser> p = makeProbeParser<OfficeXMLParser>(file_name, buffer, size);
		if (isOfficeXML(*p, error, parser_type))
			return true;
		if (error)
			return false;
	}

	if (file_name ? isArchiveStream(probe_fs, file_hdr, file_hdr_len) : isArchiveBytes(buffer, size))
	{
		parser_type = PlainTextExtractor::PARSER_ARCHIVE;
		return true;
	}

	*m_log_stream << "No maching parser found.\n";
	return false;
}

bool PlainTextExtractor::parserTypeByFileContent(const std::string& file_name, ParserType& parser_type)
{
	return impl->detectByContent(&file_name, NULL, 0, parser_type, NULL);
}

bool PlainTextExtractor::parserTypeByFileContent(const char* buffer, size_t size, ParserType& parser_type)
{
	return impl->detectByContent(NULL, buffer, size, parser_type, NULL);
}

bool PlainTextExtractor::parserTypeByFileContent(const char* file_name, ParserType& parser_type)
{
	return parserTypeByFileContent(std::string(file_name), parser_type);
}

bool PlainTextExtractor::processFile(const std::string& file_name, std::string& text)
{
	impl->m_is_encrypted = false;
	ParserType parser_type = impl->m_parser_type;
	bool fallback = false;
	std::unique_ptr<ODFOOXMLParser> probed_ooxml;
	if (parser_type == PARSER_AUTO)
		parser_type = parserTypeByFileExtension(file_name);
	if (parser_type == PARSER_AUTO)
	{
		if (!impl->detectByContent(&file_name, NULL, 0, parser_type, &probed_ooxml))
		{
			char hdr[16];
			size_t hdr_len = 0;
			bool has_active_mime = readFileHeaderPrefix(file_name, hdr, sizeof(hdr), hdr_len) &&
			                       hdr_len >= 16 && std::memcmp(hdr, "ActiveMime", 10) == 0;
			if (endsWithIgnoreCase(file_name, ".mso") || has_active_mime)
			{
				EmbeddedExtractionContext ctx = impl->buildEmbeddedContext();
				EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
				std::string mso_bytes;
				if (readBoundedBinaryFile(file_name, tls_scope.context().max_bytes, mso_bytes))
				{
					text.clear();
					return extractFromMsoBuffer(
						reinterpret_cast<const unsigned char*>(mso_bytes.data()),
						mso_bytes.size(),
						file_name,
						tls_scope.context(),
						text);
				}
			}
			return false;
		}
	}
	else
		fallback = true;
	PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
	return processFile(parser_type, fallback, file_name, text);
}

bool PlainTextExtractor::processFile(const char* file_name, char*& text)
{
	std::string plain_text;
	if (!processFile(std::string(file_name), plain_text))
		return false;
	text = new char[plain_text.length() + 1];
	std::strcpy(text, plain_text.c_str());
	return true;
}

bool PlainTextExtractor::processFile(const char* buffer, size_t size, char*& text)
{
	std::string plain_text;
	if (!processFile(buffer, size, plain_text))
		return false;
	text = new char[plain_text.length() + 1];
	std::strcpy(text, plain_text.c_str());
	return true;
}

bool PlainTextExtractor::processFile(const char* buffer, size_t size, std::string& text)
{
	impl->m_is_encrypted = false;
	ParserType parser_type = impl->m_parser_type;
	bool fallback = false;
	std::unique_ptr<ODFOOXMLParser> probed_ooxml;
	if (parser_type == PARSER_AUTO)
	{
		if (!impl->detectByContent(NULL, buffer, size, parser_type, &probed_ooxml))
		{
			bool looks_like_mso_buf = buffer &&
				((size >= 16 && std::memcmp(buffer, "ActiveMime", 10) == 0) ||
				 (size >= 8 && std::memcmp(buffer, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8) == 0));
			if (looks_like_mso_buf)
			{
				EmbeddedExtractionContext ctx = impl->buildEmbeddedContext();
				EmbeddedExtractionContext::ScopedContext tls_scope(ctx);
				text.clear();
				return extractFromMsoBuffer(
					reinterpret_cast<const unsigned char*>(buffer),
					size,
					"buffer.mso",
					tls_scope.context(),
					text);
			}
			return false;
		}
	}
	else
		fallback = true;
	PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
	return processFile(parser_type, fallback, buffer, size, text);
}

bool PlainTextExtractor::Implementation::runSingleParser(ParserType parser_type,
                                                         const std::string* file_name,
                                                         const char* buffer,
                                                         size_t size,
                                                         std::string& text)
{
	switch (parser_type)
	{
		case PARSER_RTF:
		{
			std::unique_ptr<RTFParser> rtf = makeProbeParser<RTFParser>(file_name, buffer, size);
			return parseRTF(*rtf, text);
		}
		case PARSER_ODF_OOXML:
		{
			if (ODFOOXMLParser* probed = consumeProbedOdf())
				return parseODFOOXML(*probed, text);
			std::unique_ptr<ODFOOXMLParser> odfooxml = makeProbeParser<ODFOOXMLParser>(file_name, buffer, size);
			return parseODFOOXML(*odfooxml, text);
		}
		case PARSER_XLS:
		{
			std::unique_ptr<XLSParser> xls = makeProbeParser<XLSParser>(file_name, buffer, size);
			return parseXLS(*xls, text);
		}
		case PARSER_DOC:
		{
			std::unique_ptr<DOCParser> doc = makeProbeParser<DOCParser>(file_name, buffer, size);
			return parseDOC(*doc, text);
		}
		case PARSER_PPT:
		{
			std::unique_ptr<PPTParser> ppt = makeProbeParser<PPTParser>(file_name, buffer, size);
			return parsePPT(*ppt, text);
		}
		case PARSER_HTML:
		{
			char hdr[512];
			size_t hdr_len = 0;
			bool maybe_mime = false;
			if (buffer)
			{
				maybe_mime = looksLikeMimeStart(buffer, size);
			}
			else if (file_name && !file_name->empty())
			{
				if (readFileHeaderPrefix(*file_name, hdr, sizeof(hdr), hdr_len))
					maybe_mime = looksLikeMimeStart(hdr, hdr_len);
			}
			if (maybe_mime)
			{
				std::unique_ptr<EMLParser> eml_probe = makeProbeParser<EMLParser>(file_name, buffer, size);
				if (eml_probe->isEML())
					return parseEML(*eml_probe, text);
			}
			std::unique_ptr<HTMLParser> html = makeProbeParser<HTMLParser>(file_name, buffer, size);
			std::string active_path = (file_name && !file_name->empty()) ? *file_name : m_source_path_hint;
			return parseHTML(*html, text, active_path);
		}
		case PARSER_IWORK:
		{
			std::unique_ptr<IWorkParser> iwork = makeProbeParser<IWorkParser>(file_name, buffer, size);
			return parseIWork(*iwork, text);
		}
		case PARSER_XLSB:
		{
			std::unique_ptr<XLSBParser> xlsb = makeProbeParser<XLSBParser>(file_name, buffer, size);
			return parseXLSB(*xlsb, text);
		}
		case PARSER_PDF:
		{
			std::unique_ptr<PDFParser> pdf = makeProbeParser<PDFParser>(file_name, buffer, size);
			return parsePDF(*pdf, text);
		}
		case PARSER_TXT:
		{
			std::unique_ptr<TXTParser> txt = makeProbeParser<TXTParser>(file_name, buffer, size);
			return parseTXT(*txt, text);
		}
		case PARSER_EML:
		{
			std::unique_ptr<EMLParser> eml = makeProbeParser<EMLParser>(file_name, buffer, size);
			return parseEML(*eml, text);
		}
		case PARSER_ODFXML:
		{
			std::unique_ptr<ODFXMLParser> odfxml = makeProbeParser<ODFXMLParser>(file_name, buffer, size);
			return parseODFXML(*odfxml, text);
		}
		case PARSER_OFD:
		{
			std::unique_ptr<OFDParser> ofd = makeProbeParser<OFDParser>(file_name, buffer, size);
			return parseOFD(*ofd, text);
		}
		case PARSER_UOF:
		{
			std::unique_ptr<UOFParser> uof = makeProbeParser<UOFParser>(file_name, buffer, size);
			return parseUOF(*uof, text);
		}
		case PARSER_XPS:
		{
			std::unique_ptr<XPSParser> xps = makeProbeParser<XPSParser>(file_name, buffer, size);
			return parseXPS(*xps, text);
		}
		case PARSER_OFFICEXML:
		{
			std::unique_ptr<OfficeXMLParser> oxml = makeProbeParser<OfficeXMLParser>(file_name, buffer, size);
			return parseOfficeXML(*oxml, text);
		}
		case PARSER_CEBX:
		{
			std::unique_ptr<CEBXParser> cebx = makeProbeParser<CEBXParser>(file_name, buffer, size);
			return parseCEBX(*cebx, text);
		}
		case PARSER_IMAGE:
		{
			if (!m_image_callback)
			{
				*m_log_stream << "Image format detected, but no ImageParserCallback set.\n";
				return true;
			}
			if (file_name)
			{
				std::ifstream ifs(file_name->c_str(), std::ios::binary);
				if (!ifs)
					return true;
				std::vector<char> img_buf((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
				text = m_image_callback(*file_name, img_buf.data(), img_buf.size(), m_image_user_data);
			}
			else
			{
				text = m_image_callback("image_buffer", buffer, size, m_image_user_data);
			}
			return false;
		}
		case PARSER_ARCHIVE:
		{
			logArchiveUnsupported(*m_log_stream, false);
			return true;
		}
		case PARSER_AUTO:
			return true;
	}
	return true;
}

bool PlainTextExtractor::processFile(ParserType parser_type, bool fallback, const std::string& file_name, std::string& text)
{
	if (parser_type == PARSER_AUTO)
		return processFile(file_name, text);

	bool fallback_needed = false;
	bool ok = impl->runWithFallbackAndPasswordRetry(
		parser_type,
		fallback,
		file_name,
		text,
		[&](std::string& out_text) {
			return impl->runSingleParser(parser_type, &file_name, NULL, 0, out_text);
		},
		fallback_needed);

	if (!ok && fallback_needed)
	{
		*impl->m_log_stream << "It is possible that wrong parser was selected. Trying different parsers.\n";
		ParserType detected_type;
		std::unique_ptr<ODFOOXMLParser> probed_ooxml;
		if (!impl->detectByContent(&file_name, NULL, 0, detected_type, &probed_ooxml))
			return false;
		PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
		return processFile(detected_type, false, file_name, text);
	}

	return ok;
}

bool PlainTextExtractor::processFile(ParserType parser_type, bool fallback, const char* buffer, size_t size, char*& text)
{
	std::string plain_text;
	if (!processFile(parser_type, fallback, buffer, size, plain_text))
		return false;
	text = new char[plain_text.length() + 1];
	std::strcpy(text, plain_text.c_str());
	return true;
}

bool PlainTextExtractor::processFile(ParserType parser_type, bool fallback, const char* buffer, size_t size, std::string& text)
{
	if (parser_type == PARSER_AUTO)
		return processFile(buffer, size, text);

	bool fallback_needed = false;
	bool ok = impl->runWithFallbackAndPasswordRetry(
		parser_type,
		fallback,
		"buffer",
		text,
		[&](std::string& out_text) {
			return impl->runSingleParser(parser_type, NULL, buffer, size, out_text);
		},
		fallback_needed);

	if (!ok && fallback_needed)
	{
		*impl->m_log_stream << "It is possible that wrong parser was selected. Trying different parsers.\n";
		ParserType detected_type;
		std::unique_ptr<ODFOOXMLParser> probed_ooxml;
		if (!impl->detectByContent(NULL, buffer, size, detected_type, &probed_ooxml))
			return false;
		PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
		return processFile(detected_type, false, buffer, size, text);
	}

	return ok;
}

bool PlainTextExtractor::processFile(ParserType parser_type, bool fallback, const char* file_name, char*& text)
{
	std::string plain_text;
	if (!processFile(parser_type, fallback, std::string(file_name), plain_text))
		return false;
	text = new char[plain_text.length() + 1];
	std::strcpy(text, plain_text.c_str());
	return true;
}

bool get_file_owner(const std::string& file_name, std::ostream& log_stream, std::string& owner)
{
	#ifdef WIN32
		HANDLE file = CreateFile(file_name.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE)
		{
			log_stream << "Error opening file \"" << file_name << "\" for getting owner information.\n";
			CloseHandle(file);
			return false;
		}
		PSID sid_owner;
		PSECURITY_DESCRIPTOR sec_desc;
		DWORD ret_code = GetSecurityInfo(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &sid_owner, NULL, NULL, NULL, &sec_desc);
		CloseHandle(file);
		if (ret_code != ERROR_SUCCESS)
		{
			log_stream << "Error getting owner SID.\n";
			return false;
		}
		LPTSTR account_name = NULL;
		LPTSTR domain_name = NULL;
		DWORD account_name_size = 0;
		DWORD domain_name_size = 0;
		SID_NAME_USE sid_type;
		BOOL res = LookupAccountSid(NULL, sid_owner, account_name, (LPDWORD)&account_name_size, domain_name, (LPDWORD)&domain_name_size, &sid_type);
		if (!res && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
		{
			log_stream << "Error getting buffer sizes.\n";
			return false;
		}
		account_name = (LPTSTR)GlobalAlloc(GMEM_FIXED, account_name_size);
		if (account_name == NULL)
		{
			log_stream << "Error allocating memory.\n";
			return false;
		}
		domain_name = (LPTSTR)GlobalAlloc(GMEM_FIXED, domain_name_size);
		if (domain_name == NULL)
		{
			log_stream << "Error allocating memory.\n";
			return false;
		}
		res = LookupAccountSid(NULL, sid_owner, account_name, (LPDWORD)&account_name_size, domain_name, (LPDWORD)&domain_name_size, &sid_type);
		GlobalFree(domain_name);
		if (!res)
		{
			log_stream << "Error getting account owner.\n";
			return false;
		}
		owner = account_name;
		GlobalFree(account_name);
	#else
		struct stat buf;
		if (stat(file_name.c_str(), &buf) != 0)
		{
			log_stream << "Error retrieving file information.\n";
			return false;
		}
		struct passwd* pwd = getpwuid(buf.st_uid);
		if (pwd == NULL)
		{
			log_stream << "Incorrect time value.\n";
			return false;
		}
		owner = pwd->pw_name;
	#endif
	return true;
}

bool get_file_modification_time(const std::string& file_name, std::ostream& log_stream, tm& time)
{
	struct stat buf;
	if (stat(file_name.c_str(), &buf) != 0)
	{
		log_stream << "Error retrieving file information.\n";
		return false;
	}
	tm* res = gmtime(&buf.st_mtime);
	if (res == NULL)
	{
		log_stream << "Incorrect time value.\n";
		return false;
	}
	time = *res;
	return true;
}

bool PlainTextExtractor::extractMetadata(const std::string& file_name, Metadata& metadata)
{
	ParserType parser_type = impl->m_parser_type;
	bool fallback = false;
	std::unique_ptr<ODFOOXMLParser> probed_ooxml;
	if (parser_type == PARSER_AUTO)
		parser_type = parserTypeByFileExtension(file_name);
	if (parser_type == PARSER_AUTO)
	{
		if (!impl->detectByContent(&file_name, NULL, 0, parser_type, &probed_ooxml))
			return false;
	}
	else
		fallback = true;
	PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
	return extractMetadata(parser_type, fallback, file_name, metadata);
}

bool PlainTextExtractor::extractMetadata(const char* file_name, Metadata& metadata)
{
	return extractMetadata(std::string(file_name), metadata);
}

bool PlainTextExtractor::extractMetadata(const char* buffer, size_t size, Metadata& metadata)
{
	ParserType parser_type = impl->m_parser_type;
	bool fallback = false;
	std::unique_ptr<ODFOOXMLParser> probed_ooxml;
	if (parser_type == PARSER_AUTO)
	{
		if (!impl->detectByContent(NULL, buffer, size, parser_type, &probed_ooxml))
			return false;
	}
	else
		fallback = true;
	PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
	return extractMetadata(parser_type, fallback, buffer, size, metadata);
}

bool PlainTextExtractor::extractMetadata(ParserType parser_type, bool fallback, const std::string& file_name, Metadata& metadata)
{
	if (parser_type == PARSER_AUTO)
		return extractMetadata(file_name, metadata);

	impl->m_is_encrypted = false;
	bool error = true;
	switch (parser_type)
	{
		case PARSER_RTF:
		{
			RTFParser rtf(file_name);
			error = impl->parseRTFMetadata(rtf, metadata);
			break;
		}
		case PARSER_ODF_OOXML:
		{
			if (ODFOOXMLParser* probed = impl->consumeProbedOdf())
				error = impl->parseODFOOXMLMetadata(*probed, metadata);
			else
			{
				ODFOOXMLParser odfooxml(file_name);
				error = impl->parseODFOOXMLMetadata(odfooxml, metadata);
			}
			break;
		}
		case PARSER_XLS:
		{
			XLSParser xls(file_name);
			error = impl->parseXLSMetadata(xls, metadata);
			break;
		}
		case PARSER_DOC:
		{
			DOCParser doc(file_name);
			error = impl->parseDOCMetadata(doc, metadata);
			break;
		}
		case PARSER_PPT:
		{
			PPTParser ppt(file_name);
			error = impl->parsePPTMetadata(ppt, metadata);
			break;
		}
		case PARSER_HTML:
		{
			HTMLParser html(file_name);
			error = impl->parseHTMLMetadata(html, metadata);
			break;
		}
		case PARSER_IWORK:
		{
			IWorkParser iwork(file_name);
			error = impl->parseIWorkMetadata(iwork, metadata);
			break;
		}
		case PARSER_XLSB:
		{
			XLSBParser xlsb(file_name);
			error = impl->parseXLSBMetadata(xlsb, metadata);
			break;
		}
		case PARSER_PDF:
		{
			PDFParser pdf(file_name);
			error = impl->parsePDFMetadata(pdf, metadata);
			break;
		}
		case PARSER_TXT:
		{
			//I dont think we can find metadata in txt...
			error = false;
			break;
		}
		case PARSER_EML:
		{
			EMLParser eml(file_name);
			error = impl->parseEMLMetadata(eml, metadata);
			break;
		}
		case PARSER_ODFXML:
		{
			ODFXMLParser odfxml(file_name);
			error = impl->parseODFXMLMetadata(odfxml, metadata);
			break;
		}
		case PARSER_OFD:
		{
			OFDParser ofd(file_name);
			error = impl->parseOFDMetadata(ofd, metadata);
			break;
		}
		case PARSER_UOF:
		{
			UOFParser uof(file_name);
			error = impl->parseUOFMetadata(uof, metadata);
			break;
		}
		case PARSER_XPS:
		{
			XPSParser xps(file_name);
			error = impl->parseXPSMetadata(xps, metadata);
			break;
		}
		case PARSER_OFFICEXML:
		{
			OfficeXMLParser oxml(file_name);
			error = impl->parseOfficeXMLMetadata(oxml, metadata);
			break;
		}
		case PARSER_CEBX:
		{
			CEBXParser cebx(file_name);
			error = impl->parseCEBXMetadata(cebx, metadata);
			break;
		}
		case PARSER_ARCHIVE:
		{
			logArchiveUnsupported(*impl->m_log_stream, true);
			return false;
		}
		default:
			return false;
	}

	if (error && fallback && !impl->m_is_encrypted)
	{
		*impl->m_log_stream << "It is possible that wrong parser was selected. Trying different parsers.\n";
		ParserType parser_type;
		std::unique_ptr<ODFOOXMLParser> probed_ooxml;
		if (!impl->detectByContent(&file_name, NULL, 0, parser_type, &probed_ooxml))
			return false;
		PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
		return extractMetadata(parser_type, false, file_name, metadata);
	}

	if (error)
		return false;

	if (!std::string(metadata.author()).empty())
		metadata.setAuthorType(Metadata::EXTRACTED);
	else
	{
		std::string author;
		if (!get_file_owner(file_name, *impl->m_log_stream, author))
			return false;
		metadata.setAuthor(author);
		metadata.setAuthorType(Metadata::ESTIMATED);
	}
	if (!std::string(metadata.lastModifiedBy()).empty())
		metadata.setLastModifiedByType(Metadata::EXTRACTED);
	else
	{
		if (metadata.authorType() == Metadata::EXTRACTED)
			metadata.setLastModifiedBy(metadata.author());
		else
		{
			std::string last_modified_by;
			if (!get_file_owner(file_name, *impl->m_log_stream, last_modified_by))
				return false;
			metadata.setLastModifiedBy(last_modified_by);
		}
		metadata.setLastModifiedByType(Metadata::ESTIMATED);
	}
	if (metadata.creationDate().tm_year != 0)
		metadata.setCreationDateType(Metadata::EXTRACTED);
	else
	{
		#warning TODO: It is possible that st_ctime can be used on win32.
		tm creation_date;
		if (!get_file_modification_time(file_name, *impl->m_log_stream, creation_date))
			return false;
		metadata.setCreationDate(creation_date);
		metadata.setCreationDateType(Metadata::ESTIMATED);
	}
	if (metadata.lastModificationDate().tm_year != 0)
		metadata.setLastModificationDateType(Metadata::EXTRACTED);
	else
	{
		if (metadata.creationDateType() == Metadata::EXTRACTED)
			metadata.setLastModificationDate(metadata.creationDate());
		else
		{
			tm last_modification_date;
			if (!get_file_modification_time(file_name, *impl->m_log_stream, last_modification_date))
				return false;
			metadata.setLastModificationDate(last_modification_date);
		}
		metadata.setLastModificationDateType(Metadata::ESTIMATED);
	}
	if (metadata.wordCount() != -1)
		metadata.setWordCountType(Metadata::EXTRACTED);
	else
	{
		*impl->m_log_stream << "Estimating number of words.\n";
		std::string text;
		if (!processFile(file_name, text))
			return false;
		std::istringstream in(text);
		std::string tmp;
		int word_count = 0;
		while (in >> tmp)
			word_count++;
		metadata.setWordCount(word_count);
		metadata.setWordCountType(Metadata::ESTIMATED);
	}
	if (metadata.pageCount() != -1)
		metadata.setPageCountType(Metadata::EXTRACTED);
	else if (metadata.wordCount() != Metadata::NONE)
	{
		// 250 words per page is a well known industry standard
		metadata.setPageCount(metadata.wordCount() / 250);
		if (metadata.pageCount() == 0)
			metadata.setPageCount(1);
		metadata.setPageCountType(Metadata::ESTIMATED);
	}
	return true;
}

bool PlainTextExtractor::extractMetadata(ParserType parser_type, bool fallback, const char* file_name, Metadata& metadata)
{
	return extractMetadata(parser_type, fallback, std::string(file_name), metadata);
}

bool PlainTextExtractor::extractMetadata(ParserType parser_type, bool fallback, const char* buffer, size_t size, Metadata& metadata)
{
	if (parser_type == PARSER_AUTO)
		return extractMetadata(buffer, size, metadata);

	impl->m_is_encrypted = false;
	bool error = true;
	switch (parser_type)
	{
		case PARSER_RTF:
		{
			RTFParser rtf(buffer, size);
			error = impl->parseRTFMetadata(rtf, metadata);
			break;
		}
		case PARSER_ODF_OOXML:
		{
			if (ODFOOXMLParser* probed = impl->consumeProbedOdf())
				error = impl->parseODFOOXMLMetadata(*probed, metadata);
			else
			{
				ODFOOXMLParser odfooxml(buffer, size);
				error = impl->parseODFOOXMLMetadata(odfooxml, metadata);
			}
			break;
		}
		case PARSER_XLS:
		{
			XLSParser xls(buffer, size);
			error = impl->parseXLSMetadata(xls, metadata);
			break;
		}
		case PARSER_DOC:
		{
			DOCParser doc(buffer, size);
			error = impl->parseDOCMetadata(doc, metadata);
			break;
		}
		case PARSER_PPT:
		{
			PPTParser ppt(buffer, size);
			error = impl->parsePPTMetadata(ppt, metadata);
			break;
		}
		case PARSER_HTML:
		{
			HTMLParser html(buffer, size);
			error = impl->parseHTMLMetadata(html, metadata);
			break;
		}
		case PARSER_IWORK:
		{
			IWorkParser iwork(buffer, size);
			error = impl->parseIWorkMetadata(iwork, metadata);
			break;
		}
		case PARSER_XLSB:
		{
			XLSBParser xlsb(buffer, size);
			error = impl->parseXLSBMetadata(xlsb, metadata);
			break;
		}
		case PARSER_PDF:
		{
			PDFParser pdf(buffer, size);
			error = impl->parsePDFMetadata(pdf, metadata);
			break;
		}
		case PARSER_TXT:
		{
			//I dont think we can find metadata in txt...
			error = false;
			break;
		}
		case PARSER_EML:
		{
			EMLParser eml(buffer, size);
			error = impl->parseEMLMetadata(eml, metadata);
			break;
		}
		case PARSER_ODFXML:
		{
			ODFXMLParser odfxml(buffer, size);
			error = impl->parseODFXMLMetadata(odfxml, metadata);
			break;
		}
		case PARSER_OFD:
		{
			OFDParser ofd(buffer, size);
			error = impl->parseOFDMetadata(ofd, metadata);
			break;
		}
		case PARSER_UOF:
		{
			UOFParser uof(buffer, size);
			error = impl->parseUOFMetadata(uof, metadata);
			break;
		}
		case PARSER_XPS:
		{
			XPSParser xps(buffer, size);
			error = impl->parseXPSMetadata(xps, metadata);
			break;
		}
		case PARSER_OFFICEXML:
		{
			OfficeXMLParser oxml(buffer, size);
			error = impl->parseOfficeXMLMetadata(oxml, metadata);
			break;
		}
		case PARSER_CEBX:
		{
			CEBXParser cebx(buffer, size);
			error = impl->parseCEBXMetadata(cebx, metadata);
			break;
		}
		case PARSER_ARCHIVE:
		{
			logArchiveUnsupported(*impl->m_log_stream, true);
			return false;
		}
		default:
			return false;
	}

	if (error && fallback && !impl->m_is_encrypted)
	{
		*impl->m_log_stream << "It is possible that wrong parser was selected. Trying different parsers.\n";
		ParserType parser_type;
		std::unique_ptr<ODFOOXMLParser> probed_ooxml;
		if (!impl->detectByContent(NULL, buffer, size, parser_type, &probed_ooxml))
			return false;
		PlainTextExtractor::Implementation::ScopedProbedOdf scope(impl, probed_ooxml.get());
		return extractMetadata(parser_type, false, buffer, size, metadata);
	}

	if (error)
		return false;

	if (!std::string(metadata.author()).empty())
		metadata.setAuthorType(Metadata::EXTRACTED);
	else
		metadata.setAuthorType(Metadata::NONE);
	if (!std::string(metadata.lastModifiedBy()).empty())
		metadata.setLastModifiedByType(Metadata::EXTRACTED);
	else
	{
		if (metadata.authorType() == Metadata::EXTRACTED)
		{
			metadata.setLastModifiedByType(Metadata::ESTIMATED);
			metadata.setLastModifiedBy(metadata.author());
		}
		else
			metadata.setLastModifiedByType(Metadata::NONE);
	}
	if (metadata.creationDate().tm_year != 0)
		metadata.setCreationDateType(Metadata::EXTRACTED);
	else
		metadata.setCreationDateType(Metadata::NONE);
	if (metadata.lastModificationDate().tm_year != 0)
		metadata.setLastModificationDateType(Metadata::EXTRACTED);
	else
	{
		if (metadata.creationDateType() == Metadata::EXTRACTED)
		{
			metadata.setLastModificationDateType(Metadata::ESTIMATED);
			metadata.setLastModificationDate(metadata.creationDate());
		}
		else
			metadata.setLastModificationDateType(Metadata::NONE);
	}
	if (metadata.wordCount() != -1)
		metadata.setWordCountType(Metadata::EXTRACTED);
	else
	{
		*impl->m_log_stream << "Estimating number of words.\n";
		std::string text;
		if (!processFile(buffer, size, text))
			return false;
		std::istringstream in(text);
		std::string tmp;
		int word_count = 0;
		while (in >> tmp)
			word_count++;
		metadata.setWordCount(word_count);
		metadata.setWordCountType(Metadata::ESTIMATED);
	}
	if (metadata.pageCount() != -1)
		metadata.setPageCountType(Metadata::EXTRACTED);
	else if (metadata.wordCount() != Metadata::NONE)
	{
		// 250 words per page is a well known industry standard
		metadata.setPageCount(metadata.wordCount() / 250);
		if (metadata.pageCount() == 0)
			metadata.setPageCount(1);
		metadata.setPageCountType(Metadata::ESTIMATED);
	}
	return true;
}

size_t PlainTextExtractor::getNumberOfLinks() const
{
	return impl->m_links.size();
}

void PlainTextExtractor::getParsedLinks(std::vector<Link>& links) const
{
	links = impl->m_links;
}

void PlainTextExtractor::getParsedLinks(const Link*& links, size_t& number_of_links) const
{
	if (impl->m_links.size() == 0)
	{
		links = NULL;
		number_of_links = 0;
	}
	else
	{
		links = &impl->m_links[0];
		number_of_links = impl->m_links.size();
	}
}

const Link* PlainTextExtractor::getParsedLinks() const
{
	if (impl->m_links.size() == 0)
		return NULL;
	return &impl->m_links[0];
}

size_t PlainTextExtractor::getNumberOfAttachments() const
{
	return impl->m_attachments.size();
}

void PlainTextExtractor::getAttachments(std::vector<Attachment> &eml_attachments) const
{
	eml_attachments = impl->m_attachments;
}

void PlainTextExtractor::getAttachments(const Attachment *&attachments, size_t &number_of_attachments) const
{
	if (impl->m_attachments.size() == 0)
	{
		attachments = NULL;
		number_of_attachments = 0;
	}
	else
	{
		attachments = &impl->m_attachments[0];
		number_of_attachments = impl->m_attachments.size();
	}
}

const Attachment* PlainTextExtractor::getAttachments() const
{
	if (impl->m_attachments.size() == 0)
		return NULL;
	return &impl->m_attachments[0];
}

bool PlainTextExtractor::isEncrypted() const
{
	return impl->m_is_encrypted;
}
