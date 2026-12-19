#ifndef DOCTOTEXT_CEBX_PARSER_H
#define DOCTOTEXT_CEBX_PARSER_H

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
 * Parser for Founder Apabi CEBX (Common e-Document of Blending XML, .cebx) documents.
 * Supports XDA container parsing (2/4/8-byte offsets, incremental Entry chain, ZLIB BitStreams),
 * BSG + SXC binary XML decompression (CEBX v1.2 Appendix C), StructureRoot logical paragraphs,
 * coordinate-ordered page text fallback, __main.xml metadata, URI hyperlinks, raster/IFC OCR
 * callbacks (excluding cover thumbnails), embedded annotations/attachments, and encryption detection.
 */
class CEBXParser
{
	private:
		struct Implementation;
		Implementation* impl;
		CEBXParser(const CEBXParser&);
		CEBXParser& operator=(const CEBXParser&);

	public:
		CEBXParser(const std::string& file_name);
		CEBXParser(const char* buffer, size_t size);
		~CEBXParser();

		void setVerboseLogging(bool verbose);
		void setLogStream(std::ostream& log_stream);
		void setManageXmlParser(bool manage);
		void setImageParserCallback(ImageParserCallback callback, void* user_data = NULL);
		void setPassword(const std::string& password);

		bool isCEBX();
		bool isEncryptedFile();
		void getLinks(std::vector<Link>& links);
		std::string plainText(XmlParseMode mode, FormattingStyle& formatting);
		Metadata metaData();
		bool error();
		bool encrypted();
};

#endif
