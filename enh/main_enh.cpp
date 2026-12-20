#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "doctotext_c_api.h"
#include "ocr/i_ocr_engine.h"
#include "ocr/ocr_engine_factory.h"
#include "ocr/ocr_types.h"

#ifdef DOCTOTEXT_ENH_VERSION
static constexpr const char* kVersionStr = DOCTOTEXT_ENH_VERSION;
#else
static constexpr const char* kVersionStr = DOCTOTEXT_VERSION;
#endif

namespace {

struct EnhOptions {
    bool extract_metadata = false;
    bool verbose = false;
    std::string log_file;
    std::string unzip_cmd;

    doctotext_parser_type parser_type = DOCTOTEXT_PARSER_AUTO;
    doctotext_xml_parse_mode xml_mode = DOCTOTEXT_PARSE_XML;
    doctotext_table_style table_style = DOCTOTEXT_TABLE_STYLE_TABLE_LOOK;
    doctotext_url_style url_style = DOCTOTEXT_URL_STYLE_UNDERSCORED;
    std::string list_prefix = " * ";
    bool compact_whitespace = false;

    bool parse_embedded_files = true;
    bool parse_document_images = true;
    bool enable_ocr = true;
    bool ocr_tag = false;

    doctotext_enh::ocr::OcrBackendConfig ocr_config;
    std::string input_file;
};

struct LazyOcrContext {
    doctotext_enh::ocr::OcrBackendConfig config;
    bool is_standalone_image = false;
    bool ocr_tag = false;
    bool verbose = false;
    std::string log_file;

    std::mutex mutex;
    bool init_attempted = false;
    std::unique_ptr<doctotext_enh::ocr::IOcrEngine> engine;

    std::string ProcessImage(const char* image_name, const char* image_buffer, size_t image_size) {
        if (!image_buffer || image_size == 0) {
            return "";
        }

        std::unique_lock<std::mutex> lock(mutex);
        if (!init_attempted) {
            init_attempted = true;
            std::string err;
            engine = doctotext_enh::ocr::OcrEngineFactory::CreateAndInitialize(config, &err);
            if (!engine) {
                std::cerr << "[doctotext-enh] Warning: OCR initialization failed ("
                          << (err.empty() ? "unknown error" : err) << "); skipping image OCR.\n";
                return "";
            }
        }
        if (!engine) {
            return "";
        }
        auto* active_engine = engine.get();
        lock.unlock();

        doctotext_enh::ocr::OcrImageInput input;
        input.encoded_bytes = reinterpret_cast<const uint8_t*>(image_buffer);
        input.encoded_size = image_size;
        input.image_name = image_name ? image_name : "";
        input.is_embedded = !is_standalone_image;

        const doctotext_enh::ocr::OcrResult res = active_engine->Recognize(input);
        if (!res.success) {
            if (verbose && !res.error_message.empty()) {
                std::cerr << "[doctotext-enh] OCR error on " << input.image_name
                          << ": " << res.error_message << "\n";
            }
            return "";
        }
        if (res.full_text.empty()) {
            return "";
        }
        if (ocr_tag) {
            return "[图片文字: " + res.full_text + "]";
        }
        return res.full_text;
    }
};

extern "C" const char* DOCTOTEXT_CALL EnhImageParserCallback(
    const char* image_name,
    const char* image_buffer,
    size_t image_size,
    void* user_data) {
    if (!user_data) return nullptr;
    auto* ctx = static_cast<LazyOcrContext*>(user_data);

    static thread_local std::string tls_result;
    tls_result = ctx->ProcessImage(image_name, image_buffer, image_size);
    return tls_result.empty() ? nullptr : tls_result.c_str();
}

void PrintVersion() {
    std::printf(
        "DocToText-Enhanced (doctotext-enh) v%s\n"
        "Built-in PP-OCRv6 OCR + Embedded File & Image Extraction.\n"
        "Converts DOC, XLS, XLSB, PPT, RTF, ODF, OOXML, iWork, ODFXML, OfficeXML, OFD, UOF, XPS/OXPS, CEBX, PDF, EML, HTML, and Images to plain text.\n",
        kVersionStr);
}

void PrintHelp() {
    PrintVersion();
    std::printf("\nUsage: doctotext-enh [OPTION]... [FILE]\n\n");
    std::printf("FILE\t\tname of file to convert\n\n");
    std::printf("Document Options:\n");
    std::printf("  --meta\t\t\textract metadata instead of text.\n");
    std::printf("  --rtf/--odf/--ooxml/--xls/--xlsb/--iwork/--ppt/--doc/--html/--pdf/--eml/--odfxml/--officexml/--ofd/--uof/--xps/--cebx/--txt/--image\n");
    std::printf("\t\t\t\ttry to parse as specified format first.\n");
    std::printf("  --table-style=[one-row|one-col|table-look]\tselect how tables are rendered (default: table-look).\n");
    std::printf("  --url-style=[text-only|extended|underscored]\tselect how hyperlinks are rendered (default: underscored).\n");
    std::printf("  --list-style-prefix=[PREFIX]\tprefix used for list items (default: \" * \").\n");
    std::printf("  --fix-xml\t\t\ttry to fix corrupted xml files (ODF, OOXML).\n");
    std::printf("  --strip-xml\t\t\tstrip xml tags instead of parsing them (ODF, OOXML).\n");
    std::printf("  --unzip-cmd=[COMMAND]\t\tuse COMMAND to unzip files from archives.\n");
    std::printf("  --compact-whitespace\t\tcollapse excess whitespace and blank lines.\n");
    std::printf("  --parse-embedded\t\tenable parsing embedded files/objects (default).\n");
    std::printf("  --no-parse-embedded\t\tdisable parsing embedded files/objects.\n");
    std::printf("  --parse-doc-images\t\tenable OCR for images inside documents (default).\n");
    std::printf("  --no-parse-doc-images\t\tdisable OCR for images inside documents.\n");
    std::printf("\nOCR Options:\n");
    std::printf("  --no-ocr\t\t\tdisable built-in OCR completely (both standalone and document images).\n");
    std::printf("  --ocr-engine=[NAME]\t\tOCR backend engine name (default: ppocr-v6).\n");
    std::printf("  --ocr-profile=[tiny|medium|high]\tPP-OCRv6 model profile tier (default: tiny).\n");
    std::printf("  --ocr-models=[DIR]\t\texplicit directory containing OCR model files.\n");
    std::printf("  --ocr-threads=[N]\t\tONNX Runtime intra-op threads (default: 2).\n");
    std::printf("  --ocr-limit-side=[N]\t\toverride detection max side resize limit.\n");
    std::printf("  --ocr-no-filter\t\tdisable icon/blank/aspect-ratio image filtering.\n");
    std::printf("  --[no-]ocr-auto-rotate\tenable/disable 360-deg enhanced rotation detection (default: enabled).\n");
    std::printf("  --ocr-card\t\t\tenable card/ID/ticket enhanced detection & layout formatting.\n");
    std::printf("  --ocr-tag\t\t\twrap recognized image text in [图片文字: ...] markers.\n");
    std::printf("  --ocr-opt=[KEY=VALUE]\t\tpass backend-specific option (e.g. det_db_thresh=0.25).\n");
    std::printf("\nGeneral Options:\n");
    std::printf("  --verbose\t\t\tturn on verbose logging.\n");
    std::printf("  --log-file=[PATH]\t\twrite logs to specified file.\n");
    std::printf("  --version, -V\t\t\tprint version information and exit.\n");
    std::printf("  --help, -h\t\t\tdisplay this help message and exit.\n");
}

bool ParseKeyValue(const std::string& kv, std::string& out_key, std::string& out_val) {
    const size_t eq = kv.find('=');
    if (eq == std::string::npos || eq == 0) {
        return false;
    }
    out_key = kv.substr(0, eq);
    out_val = kv.substr(eq + 1);
    return true;
}

bool ParseArgs(int argc, char* argv[], EnhOptions& opts, int& exit_code) {
    if (argc < 2) {
        PrintHelp();
        exit_code = EXIT_FAILURE;
        return false;
    }

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-V") == 0) {
            PrintVersion();
            exit_code = EXIT_SUCCESS;
            return false;
        }
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            PrintHelp();
            exit_code = EXIT_SUCCESS;
            return false;
        }
    }

    const char* last_arg = argv[argc - 1];
    if (std::strncmp(last_arg, "--", 2) == 0 ||
        (argc >= 3 && std::strcmp(argv[argc - 2], "--ocr-opt") == 0)) {
        std::cerr << "Error: missing FILE argument (got option \"" << last_arg << "\" instead).\n\n";
        PrintHelp();
        exit_code = EXIT_FAILURE;
        return false;
    }
    opts.input_file = last_arg;

    for (int i = 1; i + 1 < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--meta") opts.extract_metadata = true;
        else if (arg == "--rtf") opts.parser_type = DOCTOTEXT_PARSER_RTF;
        else if (arg == "--odfxml") opts.parser_type = DOCTOTEXT_PARSER_ODFXML;
        else if (arg == "--officexml") opts.parser_type = DOCTOTEXT_PARSER_OFFICEXML;
        else if (arg == "--ofd") opts.parser_type = DOCTOTEXT_PARSER_OFD;
        else if (arg == "--uof") opts.parser_type = DOCTOTEXT_PARSER_UOF;
        else if (arg == "--xps") opts.parser_type = DOCTOTEXT_PARSER_XPS;
        else if (arg == "--cebx") opts.parser_type = DOCTOTEXT_PARSER_CEBX;
        else if (arg == "--odf" || arg == "--ooxml") opts.parser_type = DOCTOTEXT_PARSER_ODF_OOXML;
        else if (arg == "--xls") opts.parser_type = DOCTOTEXT_PARSER_XLS;
        else if (arg == "--xlsb") opts.parser_type = DOCTOTEXT_PARSER_XLSB;
        else if (arg == "--iwork") opts.parser_type = DOCTOTEXT_PARSER_IWORK;
        else if (arg == "--ppt") opts.parser_type = DOCTOTEXT_PARSER_PPT;
        else if (arg == "--doc") opts.parser_type = DOCTOTEXT_PARSER_DOC;
        else if (arg == "--html") opts.parser_type = DOCTOTEXT_PARSER_HTML;
        else if (arg == "--pdf") opts.parser_type = DOCTOTEXT_PARSER_PDF;
        else if (arg == "--eml") opts.parser_type = DOCTOTEXT_PARSER_EML;
        else if (arg == "--txt") opts.parser_type = DOCTOTEXT_PARSER_TXT;
        else if (arg == "--image") opts.parser_type = DOCTOTEXT_PARSER_IMAGE;
        else if (arg.compare(0, 14, "--table-style=") == 0) {
            const std::string val = arg.substr(14);
            if (val == "one-row") opts.table_style = DOCTOTEXT_TABLE_STYLE_ONE_ROW;
            else if (val == "one-col") opts.table_style = DOCTOTEXT_TABLE_STYLE_ONE_COL;
            else if (val == "table-look") opts.table_style = DOCTOTEXT_TABLE_STYLE_TABLE_LOOK;
            else std::cerr << "Warning: unknown table-style \"" << val << "\" ignored.\n";
        } else if (arg.compare(0, 12, "--url-style=") == 0) {
            const std::string val = arg.substr(12);
            if (val == "text-only") opts.url_style = DOCTOTEXT_URL_STYLE_TEXT_ONLY;
            else if (val == "extended") opts.url_style = DOCTOTEXT_URL_STYLE_EXTENDED;
            else if (val == "underscored") opts.url_style = DOCTOTEXT_URL_STYLE_UNDERSCORED;
            else std::cerr << "Warning: unknown url-style \"" << val << "\" ignored.\n";
        } else if (arg.compare(0, 20, "--list-style-prefix=") == 0) {
            opts.list_prefix = arg.substr(20);
        } else if (arg == "--fix-xml") {
            opts.xml_mode = DOCTOTEXT_FIX_XML;
        } else if (arg == "--strip-xml") {
            opts.xml_mode = DOCTOTEXT_STRIP_XML;
        } else if (arg.compare(0, 12, "--unzip-cmd=") == 0) {
            opts.unzip_cmd = arg.substr(12);
        } else if (arg == "--verbose") {
            opts.verbose = true;
        } else if (arg == "--compact-whitespace") {
            opts.compact_whitespace = true;
        } else if (arg == "--parse-embedded") {
            opts.parse_embedded_files = true;
        } else if (arg == "--no-parse-embedded") {
            opts.parse_embedded_files = false;
        } else if (arg == "--parse-doc-images") {
            opts.parse_document_images = true;
        } else if (arg == "--no-parse-doc-images") {
            opts.parse_document_images = false;
        } else if (arg == "--no-ocr") {
            opts.enable_ocr = false;
        } else if (arg.compare(0, 13, "--ocr-engine=") == 0) {
            opts.ocr_config.engine_name = arg.substr(13);
        } else if (arg.compare(0, 14, "--ocr-profile=") == 0) {
            opts.ocr_config.profile = arg.substr(14);
        } else if (arg.compare(0, 13, "--ocr-models=") == 0) {
            opts.ocr_config.model_dir = arg.substr(13);
        } else if (arg.compare(0, 14, "--ocr-threads=") == 0) {
            try {
                opts.ocr_config.threads = std::max(1, std::stoi(arg.substr(14)));
            } catch (...) {
                std::cerr << "Warning: invalid --ocr-threads value ignored.\n";
            }
        } else if (arg.compare(0, 17, "--ocr-limit-side=") == 0) {
            try {
                opts.ocr_config.limit_side_len = std::max(32, std::stoi(arg.substr(17)));
            } catch (...) {
                std::cerr << "Warning: invalid --ocr-limit-side value ignored.\n";
            }
        } else if (arg == "--ocr-no-filter") {
            opts.ocr_config.enable_filter = false;
        } else if (arg == "--ocr-auto-rotate") {
            opts.ocr_config.extra_opts["auto_rotate"] = "1";
        } else if (arg == "--no-ocr-auto-rotate") {
            opts.ocr_config.extra_opts["auto_rotate"] = "0";
        } else if (arg == "--ocr-card") {
            opts.ocr_config.extra_opts["card"] = "1";
        } else if (arg == "--no-ocr-card") {
            opts.ocr_config.extra_opts["card"] = "0";
        } else if (arg == "--ocr-tag") {
            opts.ocr_tag = true;
        } else if (arg == "--no-ocr-tag") {
            opts.ocr_tag = false;
        } else if (arg.compare(0, 10, "--ocr-opt=") == 0) {
            std::string k, v;
            if (ParseKeyValue(arg.substr(10), k, v)) {
                opts.ocr_config.extra_opts[k] = v;
            } else {
                std::cerr << "Warning: invalid --ocr-opt \"" << arg.substr(10) << "\" ignored.\n";
            }
        } else if (arg == "--ocr-opt" && i + 2 < argc) {
            std::string k, v;
            const std::string next = argv[++i];
            if (ParseKeyValue(next, k, v)) {
                opts.ocr_config.extra_opts[k] = v;
            } else {
                std::cerr << "Warning: invalid --ocr-opt \"" << next << "\" ignored.\n";
            }
        } else if (arg.compare(0, 11, "--log-file=") == 0) {
            opts.log_file = arg.substr(11);
        } else {
            std::cerr << "Warning: unknown option \"" << arg << "\" ignored.\n";
        }
    }
    return true;
}

bool DetectIsStandaloneImage(const EnhOptions& opts) {
    if (opts.parser_type == DOCTOTEXT_PARSER_IMAGE) {
        return true;
    }
    if (opts.parser_type != DOCTOTEXT_PARSER_AUTO) {
        return false;
    }
    doctotext_parser_type detected = DOCTOTEXT_PARSER_AUTO;
    if (doctotext_parser_type_by_file_extension(opts.input_file.c_str(), &detected) &&
        detected == DOCTOTEXT_PARSER_IMAGE) {
        return true;
    }
    if (detected == DOCTOTEXT_PARSER_AUTO &&
        doctotext_parser_type_by_file_content(opts.input_file.c_str(), &detected) &&
        detected == DOCTOTEXT_PARSER_IMAGE) {
        return true;
    }
    return false;
}

const char* MetadataTag(doctotext_metadata_type type) {
    return (type == DOCTOTEXT_METADATA_TYPE_ESTIMATED) ? " (estimated)" : "";
}

std::string FormatTm(const struct tm* t) {
    if (!t) return "";
    char buf[64] = {0};
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", t) == 0) {
        return "";
    }
    return std::string(buf);
}

void PrintExceptionErrors(DocToTextException* exc) {
    if (!exc) return;
    const size_t cnt = doctotext_exception_error_messages_count(exc);
    for (size_t i = 0; i < cnt; ++i) {
        const char* msg = doctotext_exception_get_error_message(exc, i);
        if (msg) {
            std::cerr << "  " << msg << "\n";
        }
    }
}

} // namespace

int main(int argc, char* argv[]) {
    EnhOptions opts;
    int parse_exit = EXIT_FAILURE;
    if (!ParseArgs(argc, argv, opts, parse_exit)) {
        return parse_exit;
    }

    if (!opts.unzip_cmd.empty()) {
        doctotext_set_unzip_command(opts.unzip_cmd.c_str());
    }

    std::unique_ptr<DocToTextFormattingStyle, decltype(&doctotext_free_formatting_style)> style(
        doctotext_create_formatting_style(), &doctotext_free_formatting_style);
    std::unique_ptr<DocToTextExtractorParams, decltype(&doctotext_free_extractor_params)> params(
        doctotext_create_extractor_params(), &doctotext_free_extractor_params);
    if (!style || !params) {
        std::cerr << "Error: failed to allocate DocToText parameters.\n";
        return EXIT_FAILURE;
    }

    doctotext_formatting_style_set_table_style(style.get(), opts.table_style);
    doctotext_formatting_style_set_url_style(style.get(), opts.url_style);
    doctotext_formatting_style_set_list_prefix(style.get(), opts.list_prefix.c_str());
    doctotext_formatting_style_set_compact_whitespace(style.get(), opts.compact_whitespace ? 1 : 0);

    doctotext_extractor_params_set_formatting_style(params.get(), style.get());
    doctotext_extractor_params_set_parser_type(params.get(), opts.parser_type);
    doctotext_extractor_params_set_xml_parse_mode(params.get(), opts.xml_mode);
    doctotext_extractor_params_set_verbose_logging(params.get(), opts.verbose ? 1 : 0);
    if (!opts.log_file.empty()) {
        doctotext_extractor_params_set_log_file(params.get(), opts.log_file.c_str());
    }

    doctotext_extractor_params_set_parse_embedded_files(params.get(), opts.parse_embedded_files ? 1 : 0);

    LazyOcrContext ocr_ctx;
    ocr_ctx.config = opts.ocr_config;
    ocr_ctx.is_standalone_image = DetectIsStandaloneImage(opts);
    ocr_ctx.ocr_tag = opts.ocr_tag;
    ocr_ctx.verbose = opts.verbose;
    ocr_ctx.log_file = opts.log_file;

    if (opts.enable_ocr) {
        doctotext_extractor_params_set_image_parser_callback(params.get(), &EnhImageParserCallback, &ocr_ctx);
        doctotext_extractor_params_set_parse_document_images(params.get(), opts.parse_document_images ? 1 : 0);
    } else {
        doctotext_extractor_params_set_image_parser_callback(params.get(), nullptr, nullptr);
        doctotext_extractor_params_set_parse_document_images(params.get(), 0);
    }

    if (opts.extract_metadata) {
        DocToTextException* raw_exc = nullptr;
        std::unique_ptr<DocToTextMetadata, decltype(&doctotext_free_metadata)> meta(
            doctotext_extract_metadata(opts.input_file.c_str(), params.get(), &raw_exc),
            &doctotext_free_metadata);
        std::unique_ptr<DocToTextException, decltype(&doctotext_free_exception)> exc(
            raw_exc, &doctotext_free_exception);
        if (!meta) {
            std::cerr << "Error processing file " << opts.input_file << ".\n";
            PrintExceptionErrors(exc.get());
            return EXIT_FAILURE;
        }
        std::cout
            << "Author: " << (doctotext_metadata_author(meta.get()) ? doctotext_metadata_author(meta.get()) : "")
            << MetadataTag(doctotext_metadata_author_type(meta.get()))
            << "\nCreation time: " << FormatTm(doctotext_metadata_creation_date(meta.get()))
            << MetadataTag(doctotext_metadata_creation_date_type(meta.get()))
            << "\nLast modified by: "
            << (doctotext_metadata_last_modify_by(meta.get()) ? doctotext_metadata_last_modify_by(meta.get()) : "")
            << MetadataTag(doctotext_metadata_last_modify_by_type(meta.get()))
            << "\nLast modification time: " << FormatTm(doctotext_metadata_last_modification_date(meta.get()))
            << MetadataTag(doctotext_metadata_last_modification_date_type(meta.get()))
            << "\nPage count: " << doctotext_metadata_pages_count(meta.get())
            << MetadataTag(doctotext_metadata_pages_count_type(meta.get()))
            << "\nWord count: " << doctotext_metadata_words_count(meta.get())
            << MetadataTag(doctotext_metadata_words_count_type(meta.get()))
            << "\n";
        return EXIT_SUCCESS;
    }

    DocToTextException* raw_exc = nullptr;
    doctotext_status status = DOCTOTEXT_STATUS_OK;
    std::unique_ptr<DocToTextExtractedData, decltype(&doctotext_free_extracted_data)> data(
        doctotext_process_file_ex(opts.input_file.c_str(), params.get(), &status, &raw_exc),
        &doctotext_free_extracted_data);
    std::unique_ptr<DocToTextException, decltype(&doctotext_free_exception)> exc(
        raw_exc, &doctotext_free_exception);

    if (!data) {
        std::cerr << "Error processing file " << opts.input_file << ".\n";
        PrintExceptionErrors(exc.get());
        return EXIT_FAILURE;
    }

    const char* text = doctotext_extracted_data_get_text(data.get());
    std::printf("%s\n", text ? text : "");

    const size_t link_count = doctotext_extracted_data_get_links_count(data.get());
    if (link_count > 0) {
        DocToTextLink** links = doctotext_extracted_data_get_links(data.get());
        if (links) {
            std::printf("parsed links:\n");
            for (size_t i = 0; i < link_count; ++i) {
                const char* url = doctotext_link_get_url(links[i]);
                const char* link_text = doctotext_link_get_link_text(links[i]);
                const size_t pos = doctotext_link_get_link_position(links[i]);
                std::printf("%s @ index = %zu length = %zu\n",
                            url ? url : "", pos, link_text ? std::strlen(link_text) : 0);
            }
        }
    }

    const size_t att_count = doctotext_extracted_data_get_attachments_count(data.get());
    if (att_count > 0) {
        DocToTextAttachment** atts = doctotext_extracted_data_get_attachments(data.get());
        if (atts) {
            std::printf("parsed attachments:\n");
            for (size_t i = 0; i < att_count; ++i) {
                const char* fname = doctotext_attachment_get_file_name(atts[i]);
                std::printf("\nname: %s\n", fname ? fname : "");
                const size_t field_cnt = doctotext_attachment_fields_count(atts[i]);
                char** keys = doctotext_attachment_get_keys(atts[i]);
                for (size_t j = 0; j < field_cnt && keys; ++j) {
                    if (keys[j] && std::strcmp(keys[j], "Content-ID") != 0) {
                        DocToTextVariant* val = doctotext_attachment_get_field(atts[i], keys[j]);
                        const char* sval = val ? doctotext_variant_get_string(val) : "";
                        std::printf("field: %s, value: %s\n", keys[j], sval ? sval : "");
                    }
                }
            }
        }
    }

    return EXIT_SUCCESS;
}
