#ifndef DOCTOTEXT_UOF_PARSER_H
#define DOCTOTEXT_UOF_PARSER_H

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
 * Parser for Chinese Uniform Office Format (UOF):
 * - UOF 1.0/1.1 flat XML (.uof, GB/T 20916-2007, schemas.uof.org/cn/2003/...)
 * - UOF 2.0 ZIP package (.uot/.uos/.uop/.uof, schemas.uof.org/cn/2009/... with _XXXX suffixes)
 * - UOF 3.0 ZIP package (GB/T 44720-2024, www.nits.org.cn/uof3/zh-cn/2021/... with sharedStrings & multi-sheet layout)
 */
class UOFParser
{
	private:
		struct Implementation;
		Implementation* impl;
		UOFParser(const UOFParser&);
		UOFParser& operator=(const UOFParser&);

	public:
		UOFParser(const std::string& file_name);
		UOFParser(const char* buffer, size_t size);
		~UOFParser();

		void setVerboseLogging(bool verbose);
		void setLogStream(std::ostream& log_stream);
		void setManageXmlParser(bool manage);
		void setImageParserCallback(ImageParserCallback callback, void* user_data = NULL);
		void setPassword(const std::string& password);

		bool isUOF();
		bool isEncryptedFile();
		void getLinks(std::vector<Link>& links);
		std::string plainText(XmlParseMode mode, FormattingStyle& formatting);
		Metadata metaData();
		bool error();
		bool encrypted();
};

#endif
