#ifndef DOCTOTEXT_XPS_PARSER_H
#define DOCTOTEXT_XPS_PARSER_H

#include "formatting_style.h"
#include "link.h"
#include "plain_text_extractor.h"
#include <iostream>
#include <string>
#include <vector>

namespace doctotext
{
	class Metadata;
}

using namespace doctotext;

/**
 * Parser for Microsoft XML Paper Specification (XPS) and OpenXPS (ECMA-388, .xps/.oxps) files.
 * Supports UTF-8 and UTF-16 LE/BE FixedDocumentSequence/FixedDocument/FixedPage streams,
 * coordinate-based reading order reconstruction (RenderTransform-aware baseline Y clustering + X sorting),
 * FixedPage.NavigateUri hyperlinks, OPC core metadata, and embedded ImageBrush raster OCR callbacks.
 */
class XPSParser
{
	private:
		struct Implementation;
		Implementation* impl;
		XPSParser(const XPSParser&);
		XPSParser& operator=(const XPSParser&);

	public:
		XPSParser(const std::string& file_name);
		XPSParser(const char* buffer, size_t size);
		~XPSParser();

		void setVerboseLogging(bool verbose);
		void setLogStream(std::ostream& log_stream);
		void setManageXmlParser(bool manage);
		void setImageParserCallback(ImageParserCallback callback, void* user_data = NULL);
		void setPassword(const std::string& password);

		bool isXPS();
		bool isEncryptedFile();
		void getLinks(std::vector<Link>& links);
		std::string plainText(XmlParseMode mode, FormattingStyle& formatting);
		Metadata metaData();
		bool error();
		bool encrypted();
};

#endif
