#ifndef DOCTOTEXT_OFD_PARSER_H
#define DOCTOTEXT_OFD_PARSER_H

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
 * Parser for Chinese Open Fixed-layout Document (OFD, GB/T 33190-2016) files.
 * Supports coordinate-based reading order reconstruction (CTM-aware baseline Y clustering + X sorting),
 * templates, annotations, outlines, bookmarks, custom tags, extensions, attachments, and embedded images.
 */
class OFDParser
{
	private:
		struct Implementation;
		Implementation* impl;
		OFDParser(const OFDParser&);
		OFDParser& operator=(const OFDParser&);

	public:
		OFDParser(const std::string& file_name);
		OFDParser(const char* buffer, size_t size);
		~OFDParser();

		void setVerboseLogging(bool verbose);
		void setLogStream(std::ostream& log_stream);
		void setManageXmlParser(bool manage);
		void setImageParserCallback(ImageParserCallback callback, void* user_data = NULL);
		void setPassword(const std::string& password);

		bool isOFD();
		bool isEncryptedFile();
		void getLinks(std::vector<Link>& links);
		std::string plainText(XmlParseMode mode, FormattingStyle& formatting);
		Metadata metaData();
		bool error();
		bool encrypted();
};

#endif
