#ifndef DOCTOTEXT_PLAIN_TEXT_EXTRACTOR_H
#define DOCTOTEXT_PLAIN_TEXT_EXTRACTOR_H

#include "attachment.h"
#include "exception.h"
#include "formatting_style.h"
#include "link.h"
#include <string>
#include <vector>

namespace doctotext
{
	class Metadata;

	/**
		Image parser callback function pointer.
		\param image_name name or path of the image in the archive (e.g. "word/media/image1.png")
		\param image_buffer pointer to raw image bytes in memory
		\param image_size size in bytes of image_buffer
		\param user_data user-provided pointer passed in setImageParserCallback
		\return Extracted plain text (e.g. OCR text) to be inserted in-place into document text
	**/
	typedef std::string (*ImageParserCallback)(const std::string& image_name,
	                                          const char* image_buffer,
	                                          size_t image_size,
	                                          void* user_data);

	/**
		Password candidate callback function pointer for encrypted top-level (when no explicit password is set) and nested documents.
		\param file_hint name or path hint of the encrypted document
		\param attempt_index 0-based candidate index requested sequentially until NULL is returned
		\param user_data user-provided pointer passed in setPasswordCallback
		\return NUL-terminated UTF-8 password candidate, or NULL when empty/exhausted
	**/
	typedef const char* (*PasswordCallback)(const char* file_hint,
	                                        int attempt_index,
	                                        void* user_data);

	/**
		Archive parser callback function pointer for embedded archives inside documents (e.g. ZIP/RAR/7Z/BZ2).
		\param archive_name name or path hint of the embedded archive (e.g. "attachment.bz2")
		\param archive_buffer pointer to raw archive bytes in memory
		\param archive_size size in bytes of archive_buffer
		\param user_data user-provided pointer passed in setArchiveParserCallback
		\return Extracted plain text from the archive contents to be inserted into document text
	**/
	typedef std::string (*ArchiveParserCallback)(const std::string& archive_name,
	                                            const char* archive_buffer,
	                                            size_t archive_size,
	                                            void* user_data);

	/**
		Extracts plain text from documents. In addition it can be used to extract metadata and comments (annotations).
		Example of usage (extracting plain text):
		\code
		PlainTextExtractor extractor;
		std::string text;
		if (extractor.processFile("example.doc", text))
			std::cout << text << std::endl;
		else
			std::cerr << "Error." << std::endl;
		\endcode
		Example of usage (extracting metadata):
		\code
		PlainTextExtractor extractor;
		Metadata meta;
		if (extractor.extractMetadata("example.doc", meta))
			std::cout << meta.author << std::endl;
		else
			std::cerr << "Error." << std::endl;
		\endcode
		Note that each instance of PlainTextExtractor should be used in single thread only. One instance
		of this object cannot parse two or more files in parallel.
	**/
	class PlainTextExtractor
	{
		private:
			struct Implementation;
			Implementation* impl;

		public:

			/**
				Enumerates all supported document formats. \c PARSER_AUTO means unknown format that should be
				determined.
			**/
			enum ParserType
			{
				PARSER_AUTO,
				PARSER_RTF,
				PARSER_ODF_OOXML,
				PARSER_XLS,
				PARSER_DOC,
				PARSER_PPT,
				PARSER_HTML,
				PARSER_IWORK,
				PARSER_XLSB,
				PARSER_PDF,
				PARSER_TXT,
				PARSER_EML,
				PARSER_ODFXML,
				PARSER_IMAGE,
				PARSER_ARCHIVE, ///< Format sniffing only; archive extraction is intentionally unsupported.
				PARSER_OFD,
				PARSER_UOF,
				PARSER_XPS,
				PARSER_OFFICEXML,
				PARSER_CEBX
			};

			/**
				The constructor.
				\param parser_type restricts parser to specified document format. If set to \c PARSER_AUTO the parser
					will work with all supported documents formats.
			**/
			PlainTextExtractor(ParserType parser_type = PARSER_AUTO);

			~PlainTextExtractor();

			/**
				Enables or disables verbose logging. Verbose logging is disabled by default.
				If verbose logging is disabled only important messages and errors are logged.
				If verbose logging is enabled all messages and errors are logged.
				\warning Verbose logging can produce a lot of text, especially if the library was compiled in debug
				mode.
				\param verbose if \c true verbose logging will be enabled. If \c false verbose logging will be
				disabled.
				\see setLogStream
			**/
			void setVerboseLogging(bool verbose);

			/**
				Assign an output stream that will be used for logging messages and errors.
				It can be used to capture logs to a file, string or show them in dialog.
				\c std::cerr stream is used by default.
				\param log_stream the stream that will be used for logging
				\see setVerboseLogging
			**/
			void setLogStream(std::ostream& log_stream);

			/**
				Sets how tables, lists and urls should be formatted in plain text produced by them
				parser.
				\param style instance of structure \c FormattingStyle that specifies formatting style.
				\see FormattingStyle
			**/
			void setFormattingStyle(const FormattingStyle& style);

			void setXmlParseMode(XmlParseMode mode);

			/**
				Sets external image parser callback (for OCR or metadata extraction from embedded images).
				\param callback function pointer to ImageParserCallback
				\param user_data optional context pointer passed to callback
			**/
			void setImageParserCallback(ImageParserCallback callback, void* user_data = NULL);

			/**
				Sets external archive parser callback for unpacking embedded archive files inside documents.
				\param callback function pointer to ArchiveParserCallback
				\param user_data optional context pointer passed to callback
			**/
			void setArchiveParserCallback(ArchiveParserCallback callback, void* user_data = NULL);

			/**
				Enables or disables extracting and parsing embedded files/objects across supported document formats.
				Enabled (true) by default.
				\param parse_embedded true to parse embedded files, false to skip embedded files.
			**/
			void setParseEmbeddedFiles(bool parse_embedded);

			/**
				Enables or disables dispatching images found inside documents (PDF/Office/ODF/RTF and nested objects)
				to the registered image parser callback.
				Disabled (false) by default. Standalone image files (PARSER_IMAGE) always use the callback if set.
				\param parse_images true to invoke the image callback for images inside documents, false to skip them.
			**/
			void setParseDocumentImages(bool parse_images);

			/**
				Configures embedded attachment collection mode:
				0 = disabled (default, preserves legacy EML-only attachment list),
				1 = collect all embedded files/attachments across Office/WPS/ODF/PDF/EML/archives,
				2 = collect only unparsed/non-document attachments (e.g. exe/dll/der binary payloads).
			**/
			void setCollectEmbeddedAttachments(int mode);

			/**
				Enables or disables managing libxml2 parser by the object.
				If it is enabled (default) PlainTextExtractor object calls xmlInitParser() and xmlCleanupParser()
				functions automatically. All PlainTextExtractor objects uses a common thread-safe counter for this
				purpose. This is good if you are not using libxml2 elsewhere in the application.
				It it is disabled it is your responsibility to call xmlInitParser() and xmlCleanupParser().
				\param manage if \c true managing will be enabled, if \c false managing will be disabled.
			**/
			void setManageXmlParser(bool manage);

			/**
				Sets password used to decrypt password-protected documents (DOC/XLS/PPT/OOXML/XLSB/PDF).
			**/
			void setPassword(const std::string& password);

			/**
				Sets optional callback providing password candidates for encrypted documents when no explicit password is set (as well as nested encrypted objects).
			**/
			void setPasswordCallback(PasswordCallback callback, void* user_data = NULL);

			/**
				Sets optional original file path hint when parsing from memory buffer, used to safely resolve companion files such as Word HTML *.files/oledata.mso.
			**/
			void setSourcePathHint(const std::string& path);

			/**
				Fast single-pass probe of file type by content and whether the document requires a password.
				Returns \c true if a supported parser type was recognized, \c false otherwise.
			**/
			bool probeFile(const std::string& file_name, ParserType& parser_type, bool& is_encrypted);

			/**
				Fast single-pass probe of memory buffer type by content and whether the document requires a password.
				Returns \c true if a supported parser type was recognized, \c false otherwise.
			**/
			bool probeBuffer(const char* buffer, size_t size, ParserType& parser_type, bool& is_encrypted);

			/**
				Tries to determine document format by file name extension.
				\warning Some applications save CSV documents with "xls" extension, RTF documents with "doc"
				extension or HTML documents with "xls" or "doc" extension. In such a situation this simple test
				will fail.
				\param file_name file name or full path to file.
				\return value of \c ParserType type representing determined document format or PARSER_AUTO if
				document format cannot be determined.
				\see ParserType parserTypeByFileContent
			**/
			ParserType parserTypeByFileExtension(const std::string& file_name);

			/**
				\overload
			**/
			ParserType parserTypeByFileExtension(const char* file_name);

			/**
				Tries to determine document format by file content.
				\param file_name full path to file containing document.
				\param reference to variable of \c ParserType type that will contain determined document format
				or PARSER_AUTO if document format cannot be determined.
				\return \c true if document was processed successfully, \c false otherwise.
				\see ParserType parserTypeByFileExtension
			**/
			bool parserTypeByFileContent(const std::string& file_name, ParserType& parser_type);

			/**
				\overload
			**/
			bool parserTypeByFileContent(const char* file_name, ParserType& parser_type);

			/**
				Tries to determine document format by file content. Uses memory buffer instead of file.
				\overload
				\param buffer pointer to the file content array
				\param size size of buffer
			**/
			bool parserTypeByFileContent(const char* buffer, size_t size, ParserType& parser_type);

			/**
				Parses specified document and extracts plain text.
				\param file_name full path to file containing document.
				\param text reference to object of \c std::string class that will contain produced plain text.
				\return \c true if document was processed successfully, \c false otherwise.
				\see ParserType setFormattingStyle
			**/
			bool processFile(const std::string& file_name, std::string& text);

			/**
				\overload
				\param text reference to pointer that will point to produced plain text in form of null-terminated
					array of chars. The caller is responsible for deleting the buffer using \c delete[] operator.
			**/
			bool processFile(const char* file_name, char*& text);

			/**
				Parses specified document and extracts plain text. Uses memory buffer instead of file.
				\overload
				\param buffer pointer to the file content array
				\param size size of buffer
			**/
			bool processFile(const char* buffer, size_t size, char*& text);

			/**
				\overload
			**/
			bool processFile(const char* buffer, size_t size, std::string& text);

			/**
				Parses specified document and extracts plain text.
				\param parser_type restricts parser to specified document format. If set to \c PARSER_AUTO the parser
					will work with all supported documents formats. This argument override parser type set for
					the object.
				\param fallback if \c true parser will try to detect document format if parsing of document format
					specified in \c parser_type argument fails. This parameter is ignored if \c parser_type is
					set to \c PARSER_AUTO.
				\param file_name full path to file containing document.
				\param text reference to object of \c std::string class that will contain produced plain text.
				\return \c true if document was processed successfully, \c false otherwise.
				\see ParserType setFormattingStyle
			**/
			bool processFile(ParserType parser_type, bool fallback, const std::string& file_name, std::string& text);

			/**
				\overload
				\param text reference to pointer that will point to produced plain text in form of null-terminated
					buffer. The caller is responsible for deleting the buffer using \c delete[] operator.
			**/
			bool processFile(ParserType parser_type, bool fallback, const char* file_name, char*& text);

			/**
				Parses specified document and extracts plain text. Uses memory buffer instead of file.
				\overload
				\param buffer pointer to the file content array
				\param size size of buffer
			**/
			bool processFile(ParserType parser_type, bool fallback, const char* buffer, size_t size, char*& text);

			/**
				\overload
			**/
			bool processFile(ParserType parser_type, bool fallback, const char* buffer, size_t size, std::string& text);

			/**
				Parses specified document and extracts metadata (author, creation time, etc).
				\param file_name full path to file containing document.
				\param metadata reference to object of \c Metadata class that will contain extracted information.
				\return \c true if document was processed successfully, \c false otherwise.
				\see ParserType Metadata
			**/
			bool extractMetadata(const std::string& file_name, Metadata& metadata);

			/**
				\overload
			**/
			bool extractMetadata(const char* file_name, Metadata& metadata);

			/**
				Parses specified document and extracts metadata (author, creation time, etc). Uses memory buffer instead of file.
				\overload
				\param buffer pointer to the file content array
				\param size size of buffer
			**/
			bool extractMetadata(const char* buffer, size_t size, Metadata& metadata);

			/**
				Parses specified document and extracts metadata (author, creation time, etc).
				\param parser_type restricts parser to specified document format. If set to \c PARSER_AUTO the parser
					will work with all supported documents formats. This argument override parser type set for
					the object.
				\param fallback if \c true parser will try to detect document format if parsing of document format
					specified in \c parser_type argument fails. This parameter is ignored if \c parser_type is
					set to \c PARSER_AUTO.
				\param file_name full path to file containing document.
				\param metadata reference to object of \c Metadata class that will contain extracted information.
				\return \c true if document was processed successfully, \c false otherwise.
				\see ParserType Metadata
			**/
			bool extractMetadata(ParserType parser_type, bool fallback, const std::string& file_name, Metadata& metadata);

			/**
				\overload
			**/
			bool extractMetadata(ParserType parser_type, bool fallback, const char* file_name, Metadata& metadata);

			/**
				Parses specified document and extracts metadata (author, creation time, etc). Uses memory buffer instead of file.
				\overload
				\param buffer pointer to the file content array
				\param size size of buffer
			**/
			bool extractMetadata(ParserType parser_type, bool fallback, const char* buffer, size_t size, Metadata& metadata);

			/**
				Gets number of links in the last parsed file. Supported parsers: HTML/EML/ODF_OOXML/ODFXML.
				\return number of the links in parsed file.
				\see Link
			**/
			size_t getNumberOfLinks() const;

			/**
				Gets vector of the links in the last parsed file. Supported parsers: HTML/EML/ODF_OOXML/ODFXML.
				\see Link
			**/
			void getParsedLinks(std::vector<Link>& links) const;

			/**
				Gets table of the links in the last parsed file. Supported parsers: HTML/EML/ODF_OOXML/ODFXML.
				Note that table of links will be deleted, if \c PlainTextExtractor is deleted or another file is parsed.
				\overload
				\param links pointer to the first element in table of \c Link objects.
				\param number_of_links number of links in table.
				\see Link
			**/
			void getParsedLinks(const Link*& links, size_t& number_of_links) const;

			/**
				Gets table of the links in the last parsed file. Supported parsers: HTML/EML/ODF_OOXML/ODFXML.
				Note that table of links will be deleted, if PlainTextExtractor is deleted or another file is parsed.
				\overload
				\return pointer to the first element in table of \c Link objects.
				\see Link
			**/
			const Link* getParsedLinks() const;

			/**
				Gets vector of the attachments in the last parsed file. Only EML parser is supported for now.
				Call this method after you have processed file.
				\see Attachment
			**/
			void getAttachments(std::vector<Attachment>& attachments) const;

			/**
				Gets table of the attachments in the last parsed file. Only EML parser is supported for now.
				Call this method after you have processed file.
				Note that table of attachments will be deleted, if \c PlainTextExtractor is deleted or another file is parsed.
				\overload
				\param attachments pointer to the first element in table of \c Attachment objects.
				\param number_of_attachments number of attachments in table.
				\see Attachment
			**/
			void getAttachments(const Attachment*& attachments, size_t& number_of_attachments) const;

			/**
				Gets table of the attachments in the last parsed file. Only EML parser is supported for now.
				Call this method after you have processed file.
				Note that table of attachments will be deleted, if PlainTextExtractor is deleted or another file is parsed.
				\overload
				\return pointer to the first element in table of \c Attachment objects.
				\see Attachment
			**/
			const Attachment* getAttachments() const;

			/**
				Gets number of attachments in the last parsed file. Only EML parser is supported for now.
				Call this method after you have processed file.
				\return number of the attachments in parsed file.
				\see Attachment
			**/
			size_t getNumberOfAttachments() const;

			/**
				Checks if the last failed parsing attempt stopped because the document is encrypted
				(e.g., password-protected PDF that cannot be opened with an empty user password).
				\return \c true if the last processed document was rejected due to encryption, \c false otherwise.
			**/
			bool isEncrypted() const;
	};
}

#endif
