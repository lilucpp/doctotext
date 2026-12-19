#ifndef DOCTOTEXT_OFFICEXML_PARSER_H
#define DOCTOTEXT_OFFICEXML_PARSER_H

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
 * Parser for Microsoft / WPS Office XML formats saved as .xml:
 *   1. Word 2003 WordprocessingML (<w:wordDocument xmlns:w="http://schemas.microsoft.com/office/word/2003/wordml">)
 *   2. Excel 2003 SpreadsheetML (<Workbook xmlns="urn:schemas-microsoft-com:office:spreadsheet">)
 *   3. OOXML Flat OPC XML (<pkg:package xmlns:pkg="http://schemas.microsoft.com/office/2006/xmlPackage">)
 *
 * Extracts paragraphs, tables, headers/footers/footnotes/comments/textboxes,
 * metadata (DocumentProperties / core.xml), hyperlinks, base64-embedded raster OCR,
 * and nested embedded documents (OLE/Flat OPC parts).
 */
class OfficeXMLParser
{
	private:
		struct Implementation;
		Implementation* impl;
		OfficeXMLParser(const OfficeXMLParser&);
		OfficeXMLParser& operator=(const OfficeXMLParser&);

	public:
		OfficeXMLParser(const std::string& file_name);
		OfficeXMLParser(const char* buffer, size_t size);
		~OfficeXMLParser();

		void setVerboseLogging(bool verbose);
		void setLogStream(std::ostream& log_stream);
		void setManageXmlParser(bool manage);
		void setImageParserCallback(ImageParserCallback callback, void* user_data = NULL);
		void setPassword(const std::string& password);

		bool isOfficeXML();
		void getLinks(std::vector<Link>& links);
		std::string plainText(XmlParseMode mode, FormattingStyle& formatting);
		Metadata metaData();
		bool error();
		bool encrypted();
};

#endif
