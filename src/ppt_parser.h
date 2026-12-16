#ifndef DOCTOTEXT_PPT_PARSER_H
#define DOCTOTEXT_PPT_PARSER_H

#include "link.h"
#include <string>
#include <vector>

namespace doctotext
{
	struct FormattingStyle;
	struct Metadata;
	typedef std::string (*ImageParserCallback)(const std::string& image_name,
	                                          const char* image_buffer,
	                                          size_t image_size,
	                                          void* user_data);
}
class ThreadSafeOLEStorage;

using namespace doctotext;

class PPTParser
{
	private:
		struct Implementation;
		Implementation* impl;

	public:
		PPTParser(const std::string& file_name);
		PPTParser(const char* buffer, size_t size);
		~PPTParser();
		void setVerboseLogging(bool verbose);
		void setLogStream(std::ostream& log_stream);
		void setImageParserCallback(doctotext::ImageParserCallback callback, void* user_data = NULL);
		void setPassword(const std::string& password);
		bool isPPT();
		void getLinks(std::vector<Link>& links);
		std::string plainText(const FormattingStyle& formatting);
		std::string plainText(ThreadSafeOLEStorage& storage, const FormattingStyle& formatting);
		Metadata metaData();
		bool error();
		bool encrypted();
};

#endif
