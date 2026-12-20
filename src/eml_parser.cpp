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

#include "eml_parser.h"

#include "data_stream.h"
#include "attachment.h"
#include "html_parser.h"
#include <fstream>
#include "htmlcxx/html/CharsetConverter.h"
#include <iostream>
#include <sstream>
#include "metadata.h"
#include <stdint.h>
#include "mimetic/mimetic.h"
#include "mimetic/rfc822/rfc822.h"
#include "txt_parser.h"

using namespace mimetic;

const std::string attachment = "attachment";
const std::string multipart = "multipart/";
const std::string text = "text/";
const std::string text_html = "text/html";
const std::string text_xhtml = "text/xhtml";

static tm rfc_date_time_to_tm(const DateTime& date_time)
{
	tm tm_date_time;
	tm_date_time.tm_year = date_time.year() - 1900;
	tm_date_time.tm_mon = date_time.month().ordinal() - 1;
	tm_date_time.tm_mday = date_time.day();
	tm_date_time.tm_hour = date_time.hour();
	tm_date_time.tm_min = date_time.minute();
	tm_date_time.tm_sec = date_time.second();
	return tm_date_time;
}

struct EMLParser::Implementation
{
	bool m_error;
	std::string m_file_name;
	bool m_verbose_logging;
	std::ostream* m_log_stream;
	std::istream* m_data_stream;
	std::vector<Link> m_links;
	std::vector<doctotext::Attachment> m_attachments;

	std::string extractBasenameFromLocation(const std::string& raw_loc)
	{
		std::string loc = raw_loc;
		while (!loc.empty() && (loc[0] == ' ' || loc[0] == '\t' || loc[0] == '"' || loc[0] == '\''))
			loc.erase(0, 1);
		while (!loc.empty() && (loc[loc.size() - 1] == ' ' || loc[loc.size() - 1] == '\t' ||
		                        loc[loc.size() - 1] == '"' || loc[loc.size() - 1] == '\'' ||
		                        loc[loc.size() - 1] == '\r' || loc[loc.size() - 1] == '\n'))
			loc.erase(loc.size() - 1);
		size_t q = loc.find_first_of("?#");
		if (q != std::string::npos)
			loc.erase(q);
		size_t slash = loc.find_last_of("/\\");
		return (slash == std::string::npos) ? loc : loc.substr(slash + 1);
	}

	bool isMhtmlMetadataXmlPart(const MimeEntity& mime_entity)
	{
		const Header& header = mime_entity.header();
		const ContentType& ct = header.contentType();
		if (ct.type() != "text" || ct.subtype() != "xml")
			return false;
		if (!header.hasField("Content-Location"))
			return false;
		std::string name = extractBasenameFromLocation(header.field("Content-Location").value());
		std::transform(name.begin(), name.end(), name.begin(), ::tolower);
		return name == "filelist.xml" || name == "colorschememapping.xml" ||
		       name.compare(0, 4, "item") == 0 || name.compare(0, 5, "props") == 0;
	}

	std::string getFilename(const MimeEntity& mime_entity)
	{
		if (mime_entity.hasField(ContentDisposition::label))
		{
			const ContentDisposition& cd = mime_entity.header().contentDisposition();
			if (cd.param("filename").length())
				return std::string(cd.param("filename").c_str());
		}
		if (mime_entity.hasField("Content-Location"))
		{
			std::string base = extractBasenameFromLocation(mime_entity.header().field("Content-Location").value());
			if (!base.empty())
				return base;
		}
		if (mime_entity.hasField(ContentType::label))
		{
			const ContentType& ct = mime_entity.header().contentType();
			return "unnamed_" + ct.type() + "." + ct.subtype();
		}
		return std::string("Unknown attachment");
	}

	bool isLikelyUtf8Bytes(const std::string& s, bool html_hints_utf8)
	{
		size_t multibyte_count = 0;
		size_t i = 0;
		while (i < s.size())
		{
			unsigned char c = static_cast<unsigned char>(s[i]);
			if (c < 0x80u)
			{
				++i;
				continue;
			}
			size_t extra = 0;
			uint32_t cp = 0;
			if ((c & 0xE0u) == 0xC0u)
			{
				if (c < 0xC2u)
					return false;
				extra = 1;
				cp = c & 0x1Fu;
			}
			else if ((c & 0xF0u) == 0xE0u)
			{
				extra = 2;
				cp = c & 0x0Fu;
			}
			else if ((c & 0xF8u) == 0xF0u)
			{
				if (c > 0xF4u)
					return false;
				extra = 3;
				cp = c & 0x07u;
			}
			else
			{
				return false;
			}
			if (i + extra >= s.size())
				return false;
			for (size_t k = 1; k <= extra; ++k)
			{
				unsigned char cont = static_cast<unsigned char>(s[i + k]);
				if ((cont & 0xC0u) != 0x80u)
					return false;
				cp = (cp << 6) | (cont & 0x3Fu);
			}
			if ((extra == 2 && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) ||
			    (extra == 3 && (cp < 0x10000u || cp > 0x10FFFFu)))
			{
				return false;
			}
			++multibyte_count;
			i += extra + 1;
		}
		if (multibyte_count == 0)
			return false;
		return html_hints_utf8 || multibyte_count >= 2;
	}

	bool htmlDeclaresUtf8(const std::string& html)
	{
		size_t limit = std::min(html.size(), static_cast<size_t>(4096));
		std::string head = html.substr(0, limit);
		std::transform(head.begin(), head.end(), head.begin(), ::tolower);
		return head.find("charset=utf-8") != std::string::npos ||
		       head.find("charset=\"utf-8\"") != std::string::npos ||
		       head.find("charset='utf-8'") != std::string::npos;
	}

	bool hasNonAsciiBytes(const std::string& s)
	{
		for (size_t i = 0; i < s.size(); ++i)
		{
			if (static_cast<unsigned char>(s[i]) >= 0x80u)
				return true;
		}
		return false;
	}

	bool convertToUtf8(const std::string& charset, std::string& text)
	{
		try
		{
			htmlcxx::CharsetConverter converter(charset, "UTF-8");
			text = converter.convert(text);
			return true;
		}
		catch (htmlcxx::CharsetConverter::Exception& ex)
		{
			*m_log_stream << "Warning: Cant convert text to UTF-8 from " + charset;
			return false;
		}
	}

	void decodeBin(const MimeEntity& me, std::string& out)
	{
		std::stringstream os(std::ios::out);
		std::ostreambuf_iterator<char> oi(os);
		const ContentTransferEncoding& cte = me.header().contentTransferEncoding();
		mimetic::istring enc_algo = cte.mechanism();
		if (enc_algo == ContentTransferEncoding::base64)
		{
			if (m_verbose_logging)
				*m_log_stream << "Using base64 decoding\n";
			Base64::Decoder b64;
			decode(me.body().begin(), me.body().end(), b64, oi);
		}
		else if (enc_algo == ContentTransferEncoding::quoted_printable)
		{
			if (m_verbose_logging)
				*m_log_stream << "Using quoted_printable decoding\n";
			QP::Decoder qp;
			decode(me.body().begin(), me.body().end(), qp, oi);
		}
		else if (enc_algo.empty() ||
			enc_algo == ContentTransferEncoding::eightbit ||
			enc_algo == ContentTransferEncoding::sevenbit ||
			enc_algo == ContentTransferEncoding::binary)
		{
			if (m_verbose_logging)
				*m_log_stream << "Using eightbit/sevenbit/binary decoding\n";
			copy(me.body().begin(), me.body().end(), oi);
		}
		else
		{
			*m_log_stream << "Unknown encoding: " + enc_algo + "\n";
			copy(me.body().begin(), me.body().end(), oi);
		}
		os.flush();
		out = os.rdbuf()->str();
	}

	struct PendingTextPart
	{
		std::string plain;
		std::string charset;
		bool has_charset;
		bool is_html;
	};

	void collectTextPartsAndAttachments(const MimeEntity& mime_entity, std::vector<PendingTextPart>& out_parts)
	{
		const Header& header = mime_entity.header();
		if (isMhtmlMetadataXmlPart(mime_entity))
			return;
		if (header.contentType().type() == "text" && header.contentType().subtype() == "css" &&
		    header.hasField("Content-Location"))
			return;
		if (header.contentDisposition().str().find(attachment.c_str()) == std::string::npos &&
				header.contentType().str().substr(0, text.length()) == text)
		{
			PendingTextPart part;
			decodeBin(mime_entity, part.plain);
			part.is_html = (header.contentType().str().substr(0, text_html.length()) == text_html ||
			                header.contentType().str().substr(0, text_xhtml.length()) == text_xhtml);
			part.has_charset = header.contentType().param("charset").length() > 0;
			if (part.has_charset)
				part.charset = header.contentType().param("charset").c_str();
			out_parts.push_back(part);
			return;
		}
		else if (header.contentType().str().substr(0, multipart.length()) != multipart)
		{
			std::string plain;
			decodeBin(mime_entity, plain);

			m_attachments.push_back(doctotext::Attachment(getFilename(mime_entity)));
			m_attachments[m_attachments.size() - 1].setBinaryContent(plain);
			std::string content_type = header.contentType().str();
			std::string content_disposition = header.contentDisposition().str();
			std::string content_description = header.contentDescription().str();
			std::string content_id = header.contentId().str();
			if (!content_type.empty())
				m_attachments[m_attachments.size() - 1].addField("Content-Type", content_type);
			if (!content_disposition.empty())
				m_attachments[m_attachments.size() - 1].addField("Content-Disposition", content_disposition);
			if (!content_description.empty())
				m_attachments[m_attachments.size() - 1].addField("Content-Description", content_description);
			if (!content_id.empty())
				m_attachments[m_attachments.size() - 1].addField("Content-ID", content_id);
		}
		const MimeEntityList& parts = mime_entity.body().parts();
		MimeEntityList::const_iterator mbit = parts.begin(), meit = parts.end();
		for(; mbit != meit; ++mbit)
			collectTextPartsAndAttachments(**mbit, out_parts);
	}

	void renderCollectedTextParts(std::vector<PendingTextPart>& parts, std::string& output, const FormattingStyle& formatting)
	{
		for (size_t idx = 0; idx < parts.size(); ++idx)
		{
			std::string& plain = parts[idx].plain;
			const bool is_html = parts[idx].is_html;
			bool skip_charset_decoding = false;
			if (parts[idx].has_charset)
			{
				std::string charset_lower = parts[idx].charset;
				std::transform(charset_lower.begin(), charset_lower.end(), charset_lower.begin(), ::tolower);
				if (charset_lower == "utf-8" || charset_lower == "utf8" ||
				    isLikelyUtf8Bytes(plain, is_html && htmlDeclaresUtf8(plain)))
				{
					skip_charset_decoding = true;
				}
				else if ((charset_lower == "us-ascii" || charset_lower == "ascii") && hasNonAsciiBytes(plain))
				{
					// Leave skip_charset_decoding=false so HTMLParser/TXTParser can auto-detect encoding.
				}
				else if (convertToUtf8(parts[idx].charset, plain))
				{
					skip_charset_decoding = true;
				}
			}
			if (is_html)
			{
				HTMLParser html(plain.c_str(), plain.length());
				html.setLogStream(*m_log_stream);
				html.setVerboseLogging(m_verbose_logging);
				if (skip_charset_decoding)
					html.skipCharsetDecoding();
				plain = html.plainText(formatting);
				std::vector<Link> part_links;
				html.getLinks(part_links);
				if (html.error())
					*m_log_stream << "Warning: Error while parsing html\n";
				if (!part_links.empty())
				{
					size_t link_offset = output.length();
					for (size_t i = 0; i < part_links.size(); ++i)
					{
						part_links[i].setLinkTextPosition(part_links[i].getLinkTextPosition() + link_offset);
						m_links.push_back(part_links[i]);
					}
				}
			}
			else
			{
				if (!skip_charset_decoding)
				{
					TXTParser txt(plain.c_str(), plain.length());
					txt.setLogStream(*m_log_stream);
					txt.setVerboseLogging(m_verbose_logging);
					plain = txt.plainText();
					if (txt.error())
						*m_log_stream << "Warning: Error while parsing txt";
				}
			}
			output += plain;
			output += "\n\n";
		}
	}

	bool extractHeaderBlock(std::string& out_hdr_block)
	{
		if (!m_data_stream)
		{
			m_error = true;
			return false;
		}
		m_data_stream->clear();
		m_data_stream->seekg(0, std::ios_base::beg);
		if (!m_data_stream->good())
		{
			*m_log_stream << "Error opening file " + m_file_name + "\n";
			m_error = true;
			return false;
		}
		std::vector<char> buf(65536);
		m_data_stream->read(&buf[0], static_cast<std::streamsize>(buf.size()));
		std::streamsize nread = m_data_stream->gcount();
		m_data_stream->clear();
		m_data_stream->seekg(0, std::ios_base::beg);
		if (nread <= 0)
			return false;

		std::string sample(&buf[0], static_cast<size_t>(nread));
		size_t crlfcrlf = sample.find("\r\n\r\n");
		size_t lflf = sample.find("\n\n");
		size_t hdr_end = std::string::npos;
		if (crlfcrlf != std::string::npos && lflf != std::string::npos)
			hdr_end = std::min(crlfcrlf, lflf);
		else if (crlfcrlf != std::string::npos)
			hdr_end = crlfcrlf;
		else if (lflf != std::string::npos)
			hdr_end = lflf;
		if (hdr_end != std::string::npos)
			sample.resize(hdr_end);
		if (sample.empty() || sample.find('\0') != std::string::npos)
			return false;

		std::string low = sample;
		for (size_t i = 0; i < low.size(); ++i)
		{
			unsigned char c = static_cast<unsigned char>(low[i]);
			if (c >= 'A' && c <= 'Z')
				low[i] = static_cast<char>(c - 'A' + 'a');
		}
		auto has_hdr_field = [&](const char* field_prefix) -> bool {
			size_t pos = low.find(field_prefix);
			while (pos != std::string::npos)
			{
				if (pos == 0 || low[pos - 1] == '\n')
					return true;
				pos = low.find(field_prefix, pos + 1);
			}
			return false;
		};
		bool maybe_eml = has_hdr_field("from:") && has_hdr_field("date:");
		bool maybe_mhtml = has_hdr_field("mime-version:") && has_hdr_field("content-type:");
		if (!maybe_eml && !maybe_mhtml)
			return false;

		out_hdr_block = sample;
		out_hdr_block += "\r\n\r\n";
		return true;
	}

	bool verifyHeaderBlock(const std::string& hdr_block)
	{
		std::istringstream hdr_stream(hdr_block);
		MimeEntity mime_entity(hdr_stream);
		Header header = mime_entity.header();
		const bool has_eml_headers = header.hasField("From") && header.hasField("Date");
		const bool has_mhtml_headers =
			header.hasField("MIME-Version") && header.hasField("Content-Type") && header.contentType().isMultipart();
		return has_eml_headers || has_mhtml_headers;
	}
};

EMLParser::EMLParser(const std::string& file_name)
{
	impl = NULL;
	try
	{
		impl = new Implementation;
		impl->m_data_stream = NULL;
		impl->m_data_stream = new std::ifstream(file_name.c_str());
		impl->m_error = false;
		impl->m_verbose_logging = false;
		impl->m_log_stream = &std::cerr;
	}
	catch (std::bad_alloc& ba)
	{
		if (impl)
		{
			if (impl->m_data_stream)
				delete impl->m_data_stream;
			delete impl;
		}
		throw;
	}
}

EMLParser::EMLParser(const char* buffer, size_t size)
{
	impl = NULL;
	try
	{
		impl = new Implementation;
		impl->m_data_stream = NULL;
		impl->m_data_stream = new std::stringstream(std::string(buffer, size));
		impl->m_error = false;
		impl->m_verbose_logging = false;
		impl->m_log_stream = &std::cerr;
	}
	catch (std::bad_alloc& ba)
	{
		if (impl)
		{
			if (impl->m_data_stream)
				delete impl->m_data_stream;
			delete impl;
		}
		throw;
	}
}

EMLParser::~EMLParser()
{
	if (impl)
	{
		if (impl->m_data_stream)
			delete impl->m_data_stream;
		delete impl;
	}
}

void EMLParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void EMLParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

bool EMLParser::isEML()
{
	std::string hdr_block;
	if (!impl->extractHeaderBlock(hdr_block))
		return false;
	return impl->verifyHeaderBlock(hdr_block);
}

void EMLParser::getLinks(std::vector<Link>& links)
{
	links = impl->m_links;
}

void EMLParser::getAttachments(std::vector<doctotext::Attachment>& attachments)
{
	attachments = impl->m_attachments;
}

std::string EMLParser::plainText(const FormattingStyle& formatting)
{
	std::string text;
	impl->m_links.clear();
	impl->m_attachments.clear();
	std::string hdr_block;
	if (!impl->extractHeaderBlock(hdr_block))
	{
		impl->m_error = true;
		return text;
	}
	std::vector<Implementation::PendingTextPart> pending_parts;
	if (!impl->verifyHeaderBlock(hdr_block))
	{
		impl->m_error = true;
		return text;
	}
	impl->m_data_stream->clear();
	impl->m_data_stream->seekg(0, std::ios_base::beg);
	MimeEntity mime_entity(*impl->m_data_stream);
	impl->collectTextPartsAndAttachments(mime_entity, pending_parts);
	impl->renderCollectedTextParts(pending_parts, text, formatting);
	return text;
}

Metadata EMLParser::metaData()
{
	Metadata metadata;
	std::string hdr_block;
	if (!impl->extractHeaderBlock(hdr_block))
	{
		impl->m_error = true;
		return metadata;
	}
	if (!impl->verifyHeaderBlock(hdr_block))
	{
		impl->m_error = true;
		return metadata;
	}
	std::istringstream hdr_stream(hdr_block);
	MimeEntity mime_entity(hdr_stream);
	Header header = mime_entity.header();
	if (header.hasField("From"))
	{
		metadata.setAuthor(header.from().str());
		metadata.addField("From", header.from().str());
	}
	if (header.hasField("Date"))
	{
		DateTime creation_date(header.field("Date").value());
		metadata.setCreationDate(rfc_date_time_to_tm(creation_date));
		metadata.addField("Date", rfc_date_time_to_tm(creation_date));
	}

	std::string to = header.to().str();
	if (!to.empty())
		metadata.addField("To", to);

	std::string subject = header.subject();
	if (!subject.empty())
		metadata.addField("Subject", subject);
	std::string mime_version = header.mimeVersion().str();
	if (!mime_version.empty())
		metadata.addField("MIME-Version", mime_version);
	std::string content_type = header.contentType().str();
	if (!content_type.empty())
		metadata.addField("Content-Type", content_type);
	std::string content_disposition = header.contentDisposition().str();
	if (!content_disposition.empty())
		metadata.addField("Content-Disposition", content_disposition);
	std::string content_description = header.contentDescription().str();
	if (!content_description.empty())
		metadata.addField("Content-Description", content_description);
	std::string content_id = header.contentId().str();
	if (!content_id.empty())
		metadata.addField("Content-ID", content_id);
	std::string message_id = header.messageid().str();
	if (!message_id.empty())
		metadata.addField("Message-ID", message_id);
	std::string reply_to = header.replyto().str();
	if (!reply_to.empty())
		metadata.addField("Reply-To", reply_to);
	std::string sender = header.sender().str();
	if (!sender.empty())
		metadata.addField("Sender", sender);
	return metadata;
}

bool EMLParser::error()
{
	return impl->m_error;
}
