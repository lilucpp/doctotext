#include "../build/plain_text_extractor.h"

#include <cstring>
#include <fstream>
#include <iostream>
#include <stdint.h>
#include <string>
#include <vector>

using namespace doctotext;

namespace
{
	struct CallbackState
	{
		int expected_w;
		int expected_h;
		int expected_bpp;
		std::string expected_ext;
		int hits;
		bool valid_img;
		std::string last_name;
		std::vector<unsigned char> last_bytes;
		std::string error;

		CallbackState(int w, int h, int bpp = 1, const std::string& ext = ".bmp")
			: expected_w(w), expected_h(h), expected_bpp(bpp), expected_ext(ext), hits(0), valid_img(false)
		{}
	};

	bool ends_with(const std::string& s, const std::string& suffix)
	{
		return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

	uint32_t read_u32_le(const unsigned char* p)
	{
		return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	}

	uint16_t read_u16_le(const unsigned char* p)
	{
		return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
	}

	std::string verify_bmp_callback(const std::string& image_name,
	                                const char* image_buffer,
	                                size_t image_size,
	                                void* user_data)
	{
		CallbackState* state = static_cast<CallbackState*>(user_data);
		state->hits++;
		state->last_name = image_name;
		if (image_buffer && image_size > 0)
		{
			const unsigned char* ub = reinterpret_cast<const unsigned char*>(image_buffer);
			state->last_bytes.assign(ub, ub + image_size);
		}
		else
		{
			state->last_bytes.clear();
		}

		if (!state->expected_ext.empty() && !ends_with(image_name, state->expected_ext))
		{
			state->error = "Unexpected extension on " + image_name + ", expected " + state->expected_ext;
			return "";
		}

		if (state->expected_ext == ".jpg")
		{
			const unsigned char* buf = reinterpret_cast<const unsigned char*>(image_buffer);
			if (!buf || image_size < 4 || buf[0] != 0xFF || buf[1] != 0xD8)
			{
				state->error = "Missing JPEG SOI header";
				return "";
			}
			state->valid_img = true;
			return "[DECODED_IMAGE:" + image_name + "]";
		}

		if (state->expected_ext == ".jp2")
		{
			const unsigned char jp2_sig[12] = {0x00, 0x00, 0x00, 0x0C, 0x6A, 0x50, 0x20, 0x20, 0x0D, 0x0A, 0x87, 0x0A};
			const unsigned char j2k_sig[4] = {0xFF, 0x4F, 0xFF, 0x51};
			const unsigned char* buf = reinterpret_cast<const unsigned char*>(image_buffer);
			const bool is_jp2 = (buf && image_size >= sizeof(jp2_sig) && memcmp(buf, jp2_sig, sizeof(jp2_sig)) == 0);
			const bool is_j2k = (buf && image_size >= sizeof(j2k_sig) && memcmp(buf, j2k_sig, sizeof(j2k_sig)) == 0);
			if (!is_jp2 && !is_j2k)
			{
				state->error = "Missing JP2 or J2K signature";
				return "";
			}
			state->valid_img = true;
			return "[DECODED_IMAGE:" + image_name + "]";
		}

		if (!image_buffer || image_size < 62)
		{
			state->error = "Buffer too small for BMP";
			return "";
		}

		const unsigned char* buf = reinterpret_cast<const unsigned char*>(image_buffer);
		if (buf[0] != 'B' || buf[1] != 'M')
		{
			state->error = "Missing BMP signature";
			return "";
		}

		uint32_t offset = read_u32_le(buf + 10);
		uint32_t width = read_u32_le(buf + 18);
		int32_t height = (int32_t)read_u32_le(buf + 22);
		uint16_t bpp = read_u16_le(buf + 28);

		if (state->expected_w > 0 &&
		    (width != (uint32_t)state->expected_w || (height != state->expected_h && height != -state->expected_h)))
		{
			state->error = "Unexpected BMP dimensions";
			return "";
		}
		if ((state->expected_bpp > 0 && bpp != (uint16_t)state->expected_bpp) || offset >= image_size)
		{
			state->error = "Unexpected bpp or pixel offset";
			return "";
		}

		// Verify decoded pixel area is non-uniform (contains both dark ink and bright background)
		bool has_low = false;
		bool has_high = false;
		for (size_t i = offset; i < image_size; ++i)
		{
			if (buf[i] != 0x00 && buf[i] >= 0x80)
				has_high = true;
			if (buf[i] != 0xFF && buf[i] < 0x80)
				has_low = true;
			if (has_low && has_high)
				break;
		}
		if (!has_low || !has_high)
		{
			state->error = "Decoded BMP pixel buffer is uniform/blank";
			return "";
		}

		state->valid_img = true;
		return "[DECODED_IMAGE:" + image_name + "]";
	}

	bool run_case(const std::string& file_name,
	              int expected_w,
	              int expected_h,
	              const std::string& required_substr,
	              int expected_bpp = 1,
	              const std::string& expected_ext = ".bmp",
	              int min_hits = 1)
	{
		// 1. File-path extraction test (requires explicit setParseDocumentImages(true))
		{
			CallbackState state(expected_w, expected_h, expected_bpp, expected_ext);
			PlainTextExtractor extractor;
			extractor.setImageParserCallback(verify_bmp_callback, &state);
			extractor.setParseDocumentImages(true);
			std::string text;
			if (!extractor.processFile(file_name, text))
			{
				std::cerr << "FAIL (processFile): " << file_name << std::endl;
				return false;
			}
			if (min_hits == 0)
			{
				if (state.hits != 0)
				{
					std::cerr << "FAIL (expected 0 hits on file): " << file_name << " got hits=" << state.hits << std::endl;
					return false;
				}
			}
			else if (state.hits < min_hits || !state.valid_img)
			{
				std::cerr << "FAIL (callback check on file): " << file_name
				          << " hits=" << state.hits << " err=" << state.error << std::endl;
				return false;
			}
			if (min_hits > 0 && text.find("[DECODED_IMAGE:") == std::string::npos)
			{
				std::cerr << "FAIL (missing injected OCR/text on file): " << file_name << std::endl;
				return false;
			}
			if (!required_substr.empty() && text.find(required_substr) == std::string::npos)
			{
				std::cerr << "FAIL (missing required text on file): " << file_name << std::endl;
				return false;
			}
		}

		// 2. Memory-buffer extraction test
		{
			std::ifstream src(file_name.c_str(), std::ios_base::in | std::ios_base::binary);
			if (!src.is_open())
			{
				std::cerr << "FAIL (cannot open file): " << file_name << std::endl;
				return false;
			}
			std::string content((std::istreambuf_iterator<char>(src)), std::istreambuf_iterator<char>());
			CallbackState state(expected_w, expected_h, expected_bpp, expected_ext);
			PlainTextExtractor extractor;
			extractor.setImageParserCallback(verify_bmp_callback, &state);
			extractor.setParseDocumentImages(true);
			std::string text;
			if (!extractor.processFile(content.c_str(), content.size(), text))
			{
				std::cerr << "FAIL (processFile buffer): " << file_name << std::endl;
				return false;
			}
			if (min_hits == 0)
			{
				if (state.hits != 0)
				{
					std::cerr << "FAIL (expected 0 hits on buffer): " << file_name << " got hits=" << state.hits << std::endl;
					return false;
				}
			}
			else if (state.hits < min_hits || !state.valid_img)
			{
				std::cerr << "FAIL (callback check on buffer): " << file_name
				          << " hits=" << state.hits << " err=" << state.error << std::endl;
				return false;
			}
			if (min_hits > 0 && text.find("[DECODED_IMAGE:") == std::string::npos)
			{
				std::cerr << "FAIL (missing injected OCR/text on buffer): " << file_name << std::endl;
				return false;
			}
			if (!required_substr.empty() && text.find(required_substr) == std::string::npos)
			{
				std::cerr << "FAIL (missing required text on buffer): " << file_name << std::endl;
				return false;
			}
		}

		std::cout << "PASS: " << file_name << " (" << expected_w << "x" << expected_h
		          << " ext=" << expected_ext << " hits>=" << min_hits << ")" << std::endl;
		return true;
	}
}

int main()
{
	// Verify default parse_document_images=false does not dispatch document images even with callback set
	{
		CallbackState state(352, 91);
		PlainTextExtractor extractor;
		extractor.setImageParserCallback(verify_bmp_callback, &state);
		std::string text;
		if (!extractor.processFile("testPDF_JBIG2.pdf", text) || state.hits != 0)
		{
			std::cerr << "FAIL: default parse_document_images=false invoked callback hits=" << state.hits << std::endl;
			return 1;
		}
	}

	if (!run_case("testPDF_JBIG2.pdf", 352, 91, "This is a sample file to test images compressed using JBIG2."))
		return 1;
	if (!run_case("testPDF_CCITT_G4.pdf", 400, 100, ""))
		return 1;
	if (!run_case("testPDF_CCITT_G3.pdf", 400, 100, ""))
		return 1;
	if (!run_case("testPDF_edge_flate_dct.pdf", 520, 160, "", 0, ".jpg", 1))
		return 1;
	if (!run_case("testPDF_edge_a85_fl_dct_short.pdf", 520, 160, "", 0, ".jpg", 1))
		return 1;
	if (!run_case("testPDF_edge_rle_gray.pdf", 520, 160, "", 8, ".bmp", 1))
		return 1;
	if (!run_case("testPDF_edge_predictor15_rgb.pdf", 520, 160, "", 24, ".bmp", 1))
		return 1;
	if (!run_case("testPDF_edge_indexed_4bit.pdf", 520, 160, "", 24, ".bmp", 1))
		return 1;
	if (!run_case("testPDF_edge_cmyk_smask.pdf", 520, 160, "", 24, ".bmp", 1))
		return 1;
	if (!run_case("testPDF_edge_inline_a85_dct.pdf", 520, 160, "", 0, ".jpg", 1))
		return 1;
	if (!run_case("testPDF_edge_inline_raw_and_flate.pdf", 520, 160, "", 0, ".bmp", 2))
		return 1;
	if (!run_case("testPDF_edge_annot_and_header_scan.pdf", 0, 0, "H0", 0, ".jpg", 2))
		return 1;
	if (!run_case("testPDF_edge_flate_jpx.pdf", 520, 160, "", 0, ".jp2", 1))
		return 1;
	if (!run_case("testPDF_edge_jpx_direct.pdf", 520, 160, "", 0, ".jp2", 1))
		return 1;
	if (!run_case("testPDF_edge_dual_layer_skip.pdf", 0, 0, "DUALLAYERBODYLINE0ABCDEFGH", 0, ".jpg", 0))
		return 1;
	return 0;
}
