#ifndef DOCTOTEXT_EMBEDDED_OBJECT_EXTRACTOR_H
#define DOCTOTEXT_EMBEDDED_OBJECT_EXTRACTOR_H

#include "attachment.h"
#include "formatting_style.h"
#include "plain_text_extractor.h"
#include <cstddef>
#include <ostream>
#include <string>
#include <vector>

class DocToTextUnzip;
class ThreadSafeOLEStorage;

namespace doctotext
{
	static const int kMaxEmbedDepth = 10;
	static const int kMaxEmbedCount = 20;
	static const size_t kMaxEmbedBytes = 64ULL * 1024ULL * 1024ULL;
	static const size_t kMaxCollectedAttachments = 64u;

	struct EmbeddedExtractionContext
	{
		int depth;
		int max_depth;
		int extracted_count;
		int max_count;
		size_t max_bytes;
		FormattingStyle formatting;
		XmlParseMode xml_parse_mode;
		bool manage_xml_parser;
		bool verbose_logging;
		std::ostream* log_stream;
		ImageParserCallback image_callback;
		void* image_user_data;
		ArchiveParserCallback archive_callback;
		void* archive_user_data;
		bool is_archive_boundary;
		bool has_password;
		std::string password;
		PasswordCallback password_callback;
		void* password_user_data;
		std::vector<Attachment>* attachments;
		std::string source_path;
		std::string original_path;
		bool suppress_top_attachment;

		EmbeddedExtractionContext()
			: depth(0),
			  max_depth(kMaxEmbedDepth),
			  extracted_count(0),
			  max_count(kMaxEmbedCount),
			  max_bytes(kMaxEmbedBytes),
			  xml_parse_mode(PARSE_XML),
			  manage_xml_parser(true),
			  verbose_logging(false),
			  log_stream(NULL),
			  image_callback(NULL),
			  image_user_data(NULL),
			  archive_callback(NULL),
			  archive_user_data(NULL),
			  is_archive_boundary(false),
			  has_password(false),
			  password_callback(NULL),
			  password_user_data(NULL),
			  attachments(NULL),
			  suppress_top_attachment(false)
		{
		}

		/// Returns active thread-local context if one is installed on this thread, else NULL.
		static EmbeddedExtractionContext* current();

		/// RAII scope: installs `root_ctx` on TLS if no active context exists on this thread;
		/// otherwise exposes the active TLS context (preserving shared depth, count, and visited set).
		class ScopedContext
		{
			private:
				EmbeddedExtractionContext* m_prev;
				EmbeddedExtractionContext* m_active;
				bool m_installed;
			public:
				explicit ScopedContext(EmbeddedExtractionContext& root_ctx, bool force_install = false);
				~ScopedContext();
				EmbeddedExtractionContext& context() { return *m_active; }
		};

		/// RAII depth guard for nested extraction recursion.
		class ScopedDepth
		{
			private:
				EmbeddedExtractionContext& m_ctx;
			public:
				explicit ScopedDepth(EmbeddedExtractionContext& ctx) : m_ctx(ctx) { ++m_ctx.depth; }
				~ScopedDepth() { --m_ctx.depth; }
		};

		/// RAII guard for container source_path / original_path provenance metadata.
		class ScopedSourceMeta
		{
			private:
				EmbeddedExtractionContext& m_ctx;
				std::string m_prev_source_path;
				std::string m_prev_original_path;
			public:
				ScopedSourceMeta(EmbeddedExtractionContext& ctx,
				                 const std::string& src_path,
				                 const std::string& orig_path)
					: m_ctx(ctx),
					  m_prev_source_path(ctx.source_path),
					  m_prev_original_path(ctx.original_path)
				{
					m_ctx.source_path = src_path;
					m_ctx.original_path = orig_path;
				}
				~ScopedSourceMeta()
				{
					m_ctx.source_path = m_prev_source_path;
					m_ctx.original_path = m_prev_original_path;
				}
		};

		/// RAII guard to suppress duplicate recording when caller already tracks the outer Attachment.
		class ScopedSuppressTopAttachment
		{
			private:
				EmbeddedExtractionContext& m_ctx;
				bool m_prev;
			public:
				explicit ScopedSuppressTopAttachment(EmbeddedExtractionContext& ctx, bool suppress = true)
					: m_ctx(ctx), m_prev(ctx.suppress_top_attachment)
				{
					m_ctx.suppress_top_attachment = suppress;
				}
				~ScopedSuppressTopAttachment() { m_ctx.suppress_top_attachment = m_prev; }
		};
	};

	/// Enriches an Attachment with sha256, size, category, source_path, original_path, depth, parsed_as_text, encrypted.
	void enrichAttachmentMetadata(Attachment& att,
	                              const unsigned char* data,
	                              size_t size,
	                              const std::string& category,
	                              const std::string& source_path,
	                              const std::string& original_path,
	                              size_t depth,
	                              bool parsed_as_text,
	                              bool encrypted);

	/// Checks if an arbitrary buffer looks like plain text (UTF-8 / UTF-16 BOM / ASCII) rather than binary noise.
	bool isTextLikeBuffer(const unsigned char* data, size_t size);

	/// Parses an OLE2 `\x01Ole10Native` wrapper stream into filename + raw payload bytes.
	bool parseOle10Native(const unsigned char* data,
	                      size_t size,
	                      size_t max_bytes,
	                      std::string& out_name,
	                      std::vector<unsigned char>& out_payload);

	/// Checks if a buffer starts with a valid RFC 1950 zlib header.
	bool looksLikeZlibHeader(const unsigned char* p, size_t len);

	/// Reads up to `max_bytes` from a named stream in the current directory of `storage`.
	bool readOLEStreamBytes(ThreadSafeOLEStorage& storage,
	                        const std::string& stream_name,
	                        size_t max_bytes,
	                        std::vector<unsigned char>& out_bytes);

	/// Extracts text from an in-memory embedded file buffer with depth/count/size limits and fault isolation.
	bool extractFromEmbeddedBuffer(const unsigned char* data,
	                               size_t size,
	                               const std::string& hint_name,
	                               EmbeddedExtractionContext& ctx,
	                               std::string& out_text);

	/// Unwraps an OLE2 storage/sub-storage (Office streams, Ole10Native, CONTENTS, Package) and extracts text.
	bool extractFromOLEStorage(ThreadSafeOLEStorage& storage,
	                           const std::string& hint_name,
	                           EmbeddedExtractionContext& ctx,
	                           std::string& out_text);

	/// Scans an EMF metafile buffer for EMR_COMMENT_MULTIFORMATS embedded PDFs and extracts text.
	bool extractEmfEmbeddedObjects(const unsigned char* data,
	                                 size_t size,
	                                 const std::string& hint_name,
	                                 EmbeddedExtractionContext& ctx,
	                                 std::string& out_text);

	/// Scans an OfficeArt DrawingGroup (MSODRAWINGGROUP) buffer for EMF BLIPs containing embedded PDFs.
	bool extractOfficeArtDrawingEmbeddings(const std::vector<unsigned char>& dgg_data,
	                                       EmbeddedExtractionContext& ctx,
	                                       std::string& out_text);

	/// Dispatches an arbitrary embedded container or file buffer (detecting OLE2 wrapper containers vs direct formats).
	bool extractFromEmbeddedContainerBuffer(const unsigned char* data,
	                                        size_t size,
	                                        const std::string& hint_name,
	                                        EmbeddedExtractionContext& ctx,
	                                        std::string& out_text);

	/// Scans ZIP archive entries matching OOXML embedding directories or ODF binary OLE objects.
	void extractZipEmbeddings(DocToTextUnzip& zipfile,
	                          bool is_ooxml,
	                          EmbeddedExtractionContext& ctx,
	                          std::string& out_text);

	/// Parses an OLE 1.0 object payload (e.g. from RTF `{\*\objdata ...}`) and extracts text.
	bool extractOle1ObjData(const unsigned char* data,
	                        size_t size,
	                        EmbeddedExtractionContext& ctx,
	                        std::string& out_text);

	/// Parses a Microsoft Office `.mso` container (OLE2 + 4B-length-prefixed zlib streams or ActiveMime) and extracts text.
	bool extractFromMsoBuffer(const unsigned char* data,
	                          size_t size,
	                          const std::string& hint_name,
	                          EmbeddedExtractionContext& ctx,
	                          std::string& out_text);
}

#endif
