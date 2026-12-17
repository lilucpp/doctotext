/****************************************************************************
**
** DocToText - Converts DOC, XLS, XLSB, PPT, RTF, ODF (ODT, ODS, ODP),
**             OOXML (DOCX, XLSX, PPTX), iWork (PAGES, NUMBERS, KEYNOTE),
**             ODFXML (FODP, FODS, FODT), PDF, EML and HTML documents to plain text.
**             Extracts metadata and annotations.
**
** Copyright (c) 2006-2013, SILVERCODERS(R)
** http://silvercoders.com
**
** Project homepage: http://silvercoders.com/en/products/doctotext
**
** This program may be distributed and/or modified under the terms of the
** GNU General Public License version 2 as published by the Free Software
** Foundation and appearing in the file COPYING.GPL included in the
** packaging of this file.
**
** Please remember that any attempt to workaround the GNU General Public
** License using wrappers, pipes, client/server protocols, and so on
** is considered as license violation. If your program, published on license
** other than GNU General Public License version 2, calls some part of this
** code directly or indirectly, you have to buy commercial license.
** If you do not like our point of view, simply do not use the product.
**
** Licensees holding valid commercial license for this product
** may use this file in accordance with the license published by
** SILVERCODERS and appearing in the file COPYING.COM
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
**
*****************************************************************************/

#include "doc_parser.h"
#include "embedded_object_extractor.h"
#include <iostream>

#include "misc.h"

//Dirty hack, be we now what we are doing and this is internal library.
#define protected public
#define private public
#include "wv2/parser.h"
#include "wv2/parser9x.h"
#undef protected
#undef private

#include "wv2/fields.h"
#include "wv2/handlers.h"
#include "metadata.h"
#include "oshared.h"
#include "wv2/paragraphproperties.h"
#include "wv2/parserfactory.h"
#include <stdio.h>
#include <algorithm>
#include <memory>
#include <set>
#include <sstream>
#include <unistd.h>
#include "wv2/ustring.h"
#include <vector>
#ifdef WIN32
	#include <windows.h>
#endif
#include "wv2/word_helper.h"
#include "wv2/word97_generated.h"
#include "wv2/wvlog.h"
#include "xls_parser.h"
#include "thread_safe_ole_stream_reader.h"
#include "thread_safe_ole_storage.h"

using namespace wvWare;

struct CurrentTable
{
	bool in_table;
	std::string curr_cell_text;
	svector curr_row_cells;
	std::vector<svector> rows;
	CurrentTable() : in_table(false) {};
};

struct CurrentHeaderFooter
{
	bool in_header;
	bool in_footer;
	UString header;
	UString footer;
	CurrentHeaderFooter() : in_header(false), in_footer(false) {};
};

// constants are from MS Word Binary File Format Specification
enum FieldType
{
	FLT_NONE = 0,
	FLT_FILLIN = 0x27,
	FLT_EQ = 0x31,
	FLT_EMBED = 0x3A,
	FLT_HYPERLINK = 0x58
};

enum FieldPart
{
	FIELD_PART_NONE,
	FIELD_PART_PARAMS,
	FIELD_PART_VALUE
};

struct CurrentState
{
	CurrentTable table;
	CurrentHeaderFooter header_footer;
	std::list<std::string> obj_texts;
	std::list<std::string>::iterator obj_texts_iter;
	FieldType field_type;
	FieldPart field_part;
	UString field_params;
	UString field_value;
	CurrentState() : field_type(FLT_NONE), field_part(FIELD_PART_NONE) {};
};

struct Comment
{
	int fc;
	std::string text;
	std::string author;
};

static bool cp_to_stream_offset(const Parser* parser, std::ostream& log_stream, U32 cp, U32& stream_offset, bool* unicode_detected = NULL)
{
	const Parser9x* parser9 = dynamic_cast<const Parser9x*>(parser);
	if (parser9 == NULL)
	{
		log_stream << "This is not a 9x parser.\n";
		return false;
	}
	U32 piece = 0;
	U32 offset = cp;
	if (parser9->m_plcfpcd == NULL)
	{
		log_stream << "No pieces table found.\n";
		return false;
	}
	// Copied from wv2 code.
	PLCFIterator<Word97::PCD> it( *parser9->m_plcfpcd );
	for ( ; it.current(); ++it, ++piece ) {
		if ( it.currentLim() > cp && it.currentStart() <= cp )
		break;
		offset -= it.currentRun();
	}
	log_stream << "Piece: " << piece << ", offset: " << offset << "\n";
	PLCFIterator<Word97::PCD> it2(parser9->m_plcfpcd->at( piece ) );
	if (!it2.current())
	{
		log_stream << "Specified piece not found.\n";
		return false;
	}
	U32 fc = it2.current()->fc;   // Start FC of this piece
        log_stream << "Piece start at FC " << fc << ".\n";
        bool unicode;
        parser9->realFC(fc, unicode);
	log_stream << "After unicode transition piece start at FC " << fc << ".\n";
	if (offset != 0 )
            fc += unicode ? offset * 2 : offset;
	log_stream << "Stream offset is " << fc << ".\n";
	stream_offset = fc;
	if (unicode_detected != NULL)
		*unicode_detected = unicode;
	return true;
}

static U16 decode_compressed_word_char(U8 ch)
{
	if (ch < 0x80 || ch >= 0xA0)
		return (U16)ch;
	static const U16 cp1252_table[32] = {
		0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
		0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
		0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
		0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
	};
	return cp1252_table[ch - 0x80];
}

static bool doc_range_in_bounds(uint64_t offset, uint64_t len, uint64_t total)
{
	return offset <= total && len <= total - offset;
}

static bool read_annotation_text(const Parser9x* parser9, AbstractOLEStreamReader* reader, U32 start_cp, U32 end_cp, std::ostream& log_stream, std::string& out_text)
{
	if (!parser9 || !parser9->m_plcfpcd || end_cp <= start_cp)
		return false;

	U32 cp = start_cp;
	bool expect_mark = true;
	U16 pending_high_surrogate = 0;
	const uint64_t reader_size = reader->size();

	PLCFIterator<Word97::PCD> it(*parser9->m_plcfpcd);
	for (; it.current() && cp < end_cp; ++it)
	{
		if (it.currentLim() <= cp || it.currentStart() >= end_cp)
			continue;
		U32 piece_start = cp > it.currentStart() ? cp : it.currentStart();
		U32 piece_end = end_cp < it.currentLim() ? end_cp : it.currentLim();
		U32 fc = it.current()->fc;
		bool unicode = false;
		parser9->realFC(fc, unicode);
		U32 offset_in_piece = piece_start - it.currentStart();
		uint64_t piece_start_off = (uint64_t)fc + (unicode ? (uint64_t)offset_in_piece * 2u : (uint64_t)offset_in_piece);
		uint64_t piece_bytes = (uint64_t)(piece_end - piece_start) * (unicode ? 2u : 1u);
		if (!doc_range_in_bounds(piece_start_off, piece_bytes, reader_size))
		{
			log_stream << "Annotation text piece offset out of stream bounds.\n";
			return false;
		}
		reader->seek((U32)piece_start_off);
		for (U32 c = piece_start; c < piece_end; ++c)
		{
			U16 uc = unicode ? reader->readU16() : decode_compressed_word_char(reader->readU8());
			if (expect_mark)
			{
				if (uc != 0x05)
				{
					log_stream << "Incorrect annotation mark.\n";
					return false;
				}
				expect_mark = false;
				continue;
			}
			if (pending_high_surrogate != 0)
			{
				if (unicode && (uc & 0xFC00) == 0xDC00)
				{
					out_text += unichar_to_utf8(((unsigned int)pending_high_surrogate << 16) + uc);
					pending_high_surrogate = 0;
					continue;
				}
				out_text += unichar_to_utf8(0xFFFD);
				pending_high_surrogate = 0;
			}
			if (unicode && utf16_unichar_has_4_bytes(uc))
			{
				pending_high_surrogate = uc;
				continue;
			}
			if (uc == '\r')
				out_text += '\n';
			else if (uc >= 32 || (uc >= 8 && uc <= 13))
				out_text += unichar_to_utf8(uc);
		}
		cp = piece_end;
	}
	if (pending_high_surrogate != 0)
		out_text += unichar_to_utf8(0xFFFD);
	if (cp < end_cp)
	{
		log_stream << "Converting annotation text position to stream offset failed.\n";
		return false;
	}
	while (!out_text.empty() && out_text[out_text.size() - 1] == '\n')
		out_text.erase(out_text.size() - 1);
	return true;
}

static bool parse_comments(const Parser* parser, std::ostream& log_stream, std::vector<Comment>& comments)
{
	if (parser->fib().lcbPlcfandTxt == 0)
	{
		log_stream << "No annotations.\n";
		return true;
	}

	const Parser9x* parser9 = dynamic_cast<const Parser9x*>(parser);
	if (!parser9)
	{
		log_stream << "This is not a 9x parser.\n";
		return false;
	}

	U32 atn_part_cp = parser->fib().ccpText + parser->fib().ccpFtn + parser->fib().ccpHdd + parser->fib().ccpMcr;
	log_stream << "Annotations part at CP " << atn_part_cp << ".\n";
	AbstractOLEStreamReader* reader = parser->m_storage->createStreamReader("WordDocument");
	if (!reader)
	{
		log_stream << "Error opening WordDocument stream.\n";
		return false;
	}
	AbstractOLEStreamReader* table_reader = parser->m_storage->createStreamReader(parser9->tableStream());
	if (!table_reader)
	{
		log_stream << "Error opening table stream..\n";
		delete reader;
		return false;
	}

	U32 annotation_txts_offset = parser->fib().fcPlcfandTxt;
	U32 annotation_txts_len = parser->fib().lcbPlcfandTxt;
	uint64_t tbl_size = table_reader->size();
	if (!doc_range_in_bounds(annotation_txts_offset, annotation_txts_len, tbl_size))
	{
		log_stream << "Annotation texts table out of bounds.\n";
		delete reader;
		delete table_reader;
		return false;
	}
	if (annotation_txts_len < 8)
	{
		delete reader;
		delete table_reader;
		return true;
	}
	uint64_t annotation_txts_end = (uint64_t)annotation_txts_offset + annotation_txts_len;
	log_stream << "Annotation texts table at offset " << annotation_txts_offset << ".\n";
	table_reader->seek(annotation_txts_offset);
	U32 annotation_begin_cp = table_reader->readU32();
	std::vector<std::string> annotations;
	for (;;)
	{
		uint64_t cur_pos = (uint64_t)table_reader->tell();
		if (cur_pos > annotation_txts_end || 4u > annotation_txts_end - cur_pos)
			break;
		U32 annotation_end_cp = table_reader->readU32();
		log_stream << "Annotation text position (CP) from " << annotation_begin_cp << " to " << annotation_end_cp << ".\n";
		std::string annotation;
		if (annotation_end_cp > annotation_begin_cp)
		{
			if (!read_annotation_text(parser9, reader, atn_part_cp + annotation_begin_cp, atn_part_cp + annotation_end_cp, log_stream, annotation))
			{
				delete reader;
				delete table_reader;
				return false;
			}
		}
		log_stream << "Annotation text: \"" << annotation << "\"\n";
		annotations.push_back(annotation);
		if (parser->fib().ccpAtn <= 1 || annotation_end_cp >= parser->fib().ccpAtn - 1)
			break;
		annotation_begin_cp = annotation_end_cp;
	}

	U32 annotation_owners_offset = parser->fib().fcGrpXstAtnOwners;
	U32 annotation_owners_len = parser->fib().lcbGrpXstAtnOwners;
	log_stream << "Annotation owners table at offset " << annotation_owners_offset << " has length " << annotation_owners_len << ".\n";
	std::vector<std::string> owners;
	if (annotation_owners_len > 0 && !doc_range_in_bounds(annotation_owners_offset, annotation_owners_len, tbl_size))
	{
		log_stream << "Annotation owners table out of bounds.\n";
		annotation_owners_len = 0;
	}
	table_reader->seek(annotation_owners_offset);
	for (U32 total_len = 0; total_len + 2 <= annotation_owners_len;)
	{
		U16 len = table_reader->readU16();
		total_len += 2;
		std::string owner;
		if ((U32)len * 2 > annotation_owners_len - total_len)
		{
			log_stream << "Something is wrong with XST table. Authors of comments could not be parsed.\n";
			owners.clear();
			break;
		}
		for (U16 i = 0; i < len; i++)
		{
			U16 uc = table_reader->readU16();
			total_len += 2;
			if (utf16_unichar_has_4_bytes(uc) && i + 1 < len)
			{
				U16 uc2 = table_reader->readU16();
				total_len += 2;
				++i;
				if ((uc2 & 0xFC00) == 0xDC00)
					owner += unichar_to_utf8(((unsigned int)uc << 16) + uc2);
				else
				{
					owner += unichar_to_utf8(0xFFFD);
					if (uc2 != 0)
						owner += unichar_to_utf8(uc2);
				}
			}
			else if (uc != 0)
				owner += unichar_to_utf8(uc);
		}
		log_stream << "Owner \"" << owner << "\" found.\n";
		owners.push_back(owner);
	}

	U32 annotation_refs_offset = parser->fib().fcPlcfandRef;
	log_stream << "Annotation refs table at offset " << annotation_refs_offset << ".\n";
	table_reader->seek(annotation_refs_offset);
	for (int i = 0;; i++)
	{
		U32 annotation_ref_cp = table_reader->readU32();
		if (annotation_ref_cp >= parser->fib().ccpText)
			break;
		log_stream << "Annotation " << i << " references text at CP " << annotation_ref_cp << ".\n";
		U32 stream_offset;
		if (!cp_to_stream_offset(parser, log_stream, annotation_ref_cp, stream_offset))
		{
			log_stream << "Converting annotation reference position to stream offset failed.\n";
			delete reader;
			delete table_reader;
			return false;
		}
		if (i < annotations.size())
		{
			log_stream << "Annotation " << i << " references text at stream offset " << stream_offset << ".\n";
			Comment c;
			c.fc = stream_offset;
			c.text = annotations[i];
			comments.push_back(c);
		}
	}
	table_reader->seek(annotation_refs_offset + 4 * (comments.size() + 1));
	for (int i = 0; i < comments.size(); i++)
	{
		Word97::ATRD atrd(table_reader);
		if (atrd.ibst < owners.size())
		{
			log_stream << "Annotation owner is \"" << owners[atrd.ibst] << "\", index " << atrd.ibst << ".\n";
			comments[i].author = owners[atrd.ibst];
		}
	}
	delete table_reader;
	delete reader;
	return true;
}

struct DocEmbeddedImage
{
	uint32_t fc;
	uint32_t cp;
	std::string name;
	std::string ext;
	std::vector<char> data;
	bool emitted;
};

static uint16_t doc_read_u16_le(const uint8_t* p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t doc_read_u32_le(const uint8_t* p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const size_t kMaxDocEmbeddedImageBytes = static_cast<size_t>(8) * 1024u * 1024u;
static const size_t kMaxDocTableBytes = static_cast<size_t>(64) * 1024u * 1024u;
static const size_t kMaxDocPicfOverheadBytes = static_cast<size_t>(64) * 1024u;

static std::string detect_blip_ext(const uint8_t* img_bytes, size_t img_size, uint16_t rec_type)
{
	if (img_size >= 4 && memcmp(img_bytes, "\x89PNG", 4) == 0)
		return "png";
	if (img_size >= 3 && img_bytes[0] == 0xFF && img_bytes[1] == 0xD8)
		return "jpg";
	if (img_size >= 2 && memcmp(img_bytes, "BM", 2) == 0)
		return "bmp";
	if (img_size >= 4 && (memcmp(img_bytes, "II*\0", 4) == 0 || memcmp(img_bytes, "MM\0*", 4) == 0))
		return "tif";
	if (rec_type == 0xF01D || rec_type == 0xF02A)
		return "jpg";
	if (rec_type == 0xF029)
		return "tif";
	if (rec_type == 0xF01F)
		return "bmp";
	return "png";
}

static bool extract_raster_blip_record(const uint8_t* rec, size_t max_len, std::ostream& log_stream, std::vector<char>& out_data, std::string& out_ext)
{
	if (max_len < 8)
		return false;
	uint16_t ver_inst = doc_read_u16_le(rec);
	uint16_t rec_type = doc_read_u16_le(rec + 2);
	uint32_t rec_len = doc_read_u32_le(rec + 4);
	if (rec_type < 0xF01D || rec_type > 0xF02A || rec_len > max_len - 8)
		return false;

	uint16_t inst = ver_inst >> 4;
	size_t header_skip = 17;
	if (inst == 0x6E1 || inst == 0x46B || inst == 0x6E3 || inst == 0x6E5 || inst == 0x7A9)
		header_skip = 33;
	else if (rec_len >= 37)
	{
		const uint8_t* p33 = rec + 8 + 33;
		if (memcmp(p33, "\x89PNG", 4) == 0 ||
		    (p33[0] == 0xFF && p33[1] == 0xD8) ||
		    memcmp(p33, "BM", 2) == 0 ||
		    memcmp(p33, "II*\0", 4) == 0 ||
		    memcmp(p33, "MM\0*", 4) == 0)
		{
			header_skip = 33;
		}
	}

	if (rec_len <= header_skip)
		return false;

	size_t img_size = (size_t)rec_len - header_skip;
	if (img_size > kMaxDocEmbeddedImageBytes)
	{
		log_stream << "Skipping doc embedded image larger than 8 MB (" << img_size << " bytes).\n";
		return false;
	}

	const uint8_t* img_bytes = rec + 8 + header_skip;
	out_data.assign(reinterpret_cast<const char*>(img_bytes), reinterpret_cast<const char*>(img_bytes) + img_size);
	out_ext = detect_blip_ext(img_bytes, img_size, rec_type);
	return true;
}

static bool extract_raster_blip_from_picf(const uint8_t* picf, size_t picf_len, std::ostream& log_stream, std::vector<char>& out_data, std::string& out_ext)
{
	if (picf_len < 68)
		return false;
	uint32_t lcb = doc_read_u32_le(picf);
	uint16_t cb_header = doc_read_u16_le(picf + 4);
	uint16_t mm = doc_read_u16_le(picf + 6);
	if (cb_header < 68 || cb_header >= picf_len)
		return false;
	if (mm != 0x0064 && mm != 0x0066)
		return false;

	size_t picf_end = picf_len;
	if (lcb >= cb_header && (size_t)lcb < picf_end)
		picf_end = (size_t)lcb;

	size_t pos = cb_header;
	if (mm == 0x0066 && pos + 8 <= picf_end)
	{
		uint16_t rt = doc_read_u16_le(picf + pos + 2);
		if (rt != 0xF004 && rt != 0xF007)
		{
			size_t cch = picf[pos];
			if (pos + 1 + cch + 8 <= picf_end)
				pos += 1 + cch;
		}
	}

	while (pos + 8 <= picf_end)
	{
		uint16_t ver_inst = doc_read_u16_le(picf + pos);
		uint16_t rec_type = doc_read_u16_le(picf + pos + 2);
		uint32_t rec_len = doc_read_u32_le(picf + pos + 4);
		uint16_t ver = ver_inst & 0x0F;

		if (rec_len > picf_end - (pos + 8))
			break;

		if (rec_type >= 0xF01D && rec_type <= 0xF02A)
		{
			if (extract_raster_blip_record(picf + pos, picf_end - pos, log_stream, out_data, out_ext))
				return true;
			pos += 8 + (size_t)rec_len;
		}
		else if (rec_type == 0xF007) // msofbtBSE
		{
			size_t fbse_end = pos + 8 + (size_t)rec_len;
			if (rec_len >= 36)
			{
				size_t cb_name = picf[pos + 8 + 33];
				if (cb_name <= (size_t)rec_len - 36)
				{
					size_t blip_off = pos + 8 + 36 + cb_name;
					if (blip_off + 8 <= fbse_end &&
					    extract_raster_blip_record(picf + blip_off, fbse_end - blip_off, log_stream, out_data, out_ext))
					{
						return true;
					}
				}
			}
			pos = fbse_end;
		}
		else if (ver == 0x0F)
		{
			pos += 8;
		}
		else
		{
			pos += 8 + (size_t)rec_len;
		}
	}
	return false;
}

static size_t doc_sprm_operand_size(uint16_t opcode, const uint8_t* operand_ptr, size_t avail)
{
	uint16_t spra = (opcode >> 13) & 0x07;
	static const size_t fixed_sizes[8] = { 1, 1, 2, 4, 2, 2, 0, 3 };
	if (spra != 6)
		return fixed_sizes[spra];
	if (avail < 1)
		return avail + 1;
	return 1 + (size_t)operand_ptr[0];
}

static void parse_floating_images(const Parser* parser, AbstractOLEStreamReader* reader, AbstractOLEStreamReader* table_reader, std::ostream& log_stream, std::vector<DocEmbeddedImage>& images)
{
	if (parser->fib().fcPlcspaMom == 0 || parser->fib().lcbPlcspaMom < 4)
	{
		log_stream << "No main document shapes/images (PlcspaMom empty).\n";
		return;
	}

	const uint64_t tbl_size = table_reader->size();
	const uint64_t doc_size = reader->size();

	// 1. Read Blip Store Entries (msofbtBSE) from fcDggInfo
	struct BlipEntry {
		uint8_t format_type;
		uint32_t size;
		uint32_t foDelay;
	};
	std::vector<BlipEntry> blips;

	U32 dgg_offset = parser->fib().fcDggInfo;
	U32 dgg_len = parser->fib().lcbDggInfo;
	if (dgg_len > 0 && dgg_len <= kMaxDocTableBytes && doc_range_in_bounds(dgg_offset, dgg_len, tbl_size))
	{
		table_reader->seek(dgg_offset);
		std::vector<uint8_t> dgg(dgg_len);
		if (table_reader->read(dgg.data(), dgg_len))
		{
			for (size_t i = 0; i + 8 <= dgg.size(); )
			{
				uint16_t ver_inst = doc_read_u16_le(&dgg[i]);
				uint16_t rec_type = doc_read_u16_le(&dgg[i + 2]);
				uint32_t rec_len = doc_read_u32_le(&dgg[i + 4]);
				uint16_t ver = ver_inst & 0x0F;
				if (rec_len > dgg.size() - (i + 8))
					break;

				if (rec_type == 0xF007) // msofbtBSE
				{
					if (i + 8 + 36 <= dgg.size())
					{
						BlipEntry be;
						be.format_type = dgg[i + 8];
						be.size = doc_read_u32_le(&dgg[i + 8 + 20]);
						be.foDelay = doc_read_u32_le(&dgg[i + 8 + 28]);
						blips.push_back(be);
					}
					i += 8 + rec_len;
				}
				else if (ver == 0x0F)
				{
					i += 8;
				}
				else
				{
					i += 8 + rec_len;
				}
			}
		}
	}

	// 2. Read CPs from PlcspaMom
	U32 spa_offset = parser->fib().fcPlcspaMom;
	U32 spa_len = parser->fib().lcbPlcspaMom;
	std::vector<uint32_t> cps;
	if (spa_len >= 4 && spa_len <= kMaxDocTableBytes && doc_range_in_bounds(spa_offset, spa_len, tbl_size))
	{
		table_reader->seek(spa_offset);
		size_t n = (spa_len - 4) / 30;
		for (size_t i = 0; i < n; ++i)
		{
			uint32_t cp = table_reader->readU32();
			cps.push_back(cp);
		}
	}

	// 3. Read image raw bytes from WordDocument stream at foDelay
	size_t num_images = std::min(cps.size(), blips.size());
	for (size_t i = 0; i < num_images; ++i)
	{
		uint32_t fo = blips[i].foDelay;
		if (!doc_range_in_bounds(fo, 8u, doc_size))
			continue;

		uint8_t rec_hdr[8];
		reader->seek(fo);
		if (!reader->read(rec_hdr, 8))
			continue;
		uint16_t rec_type = doc_read_u16_le(rec_hdr + 2);
		uint32_t rec_len = doc_read_u32_le(rec_hdr + 4);
		if (rec_type < 0xF01D || rec_type > 0xF02A)
			continue;
		if (rec_len > kMaxDocEmbeddedImageBytes + 33u)
		{
			log_stream << "Skipping floating doc image record larger than 8 MB (" << rec_len << " bytes).\n";
			continue;
		}
		if (!doc_range_in_bounds((uint64_t)fo + 8u, rec_len, doc_size))
			continue;

		std::vector<uint8_t> blip_rec(8u + rec_len);
		reader->seek(fo);
		if (!reader->read(blip_rec.data(), blip_rec.size()))
			continue;

		DocEmbeddedImage img;
		img.cp = cps[i];
		img.emitted = false;
		if (extract_raster_blip_record(blip_rec.data(), blip_rec.size(), log_stream, img.data, img.ext))
		{
			U32 stream_offset = 0;
			if (cp_to_stream_offset(parser, log_stream, img.cp, stream_offset))
				img.fc = stream_offset;
			else
				img.fc = 0;

			images.push_back(img);
			log_stream << "Extracted floating doc image at CP " << img.cp << " (FC " << img.fc << "), size " << img.data.size() << " bytes.\n";
		}
	}
}

static void parse_inline_images(const Parser* parser, const Parser9x* parser9, AbstractOLEStreamReader* reader, AbstractOLEStreamReader* table_reader, std::ostream& log_stream, std::vector<DocEmbeddedImage>& images)
{
	if (!parser9 || !parser9->m_plcfpcd || parser->fib().nFib < Word8nFib)
		return;
	U32 bte_offset = parser->fib().fcPlcfbteChpx;
	U32 bte_len = parser->fib().lcbPlcfbteChpx;
	const uint64_t tbl_size = table_reader->size();
	if (bte_len < 12 || bte_len > kMaxDocTableBytes || !doc_range_in_bounds(bte_offset, bte_len, tbl_size))
		return;

	AbstractOLEStreamReader* data_reader = parser->m_storage->createStreamReader("Data");
	if (!data_reader)
		return;
	const uint64_t data_size = data_reader->size();
	if (data_size < 68u)
	{
		delete data_reader;
		return;
	}

	const uint64_t doc_size = reader->size();

	struct PieceSpan
	{
		uint64_t fc_start;
		uint64_t fc_end;
		bool unicode;
	};
	std::vector<PieceSpan> pieces;
	{
		PLCFIterator<Word97::PCD> it(*parser9->m_plcfpcd);
		for (; it.current(); ++it)
		{
			U32 cp_run = it.currentLim() > it.currentStart() ? it.currentLim() - it.currentStart() : 0;
			if (cp_run == 0)
				continue;
			U32 fc = it.current()->fc;
			bool unicode = false;
			parser9->realFC(fc, unicode);
			uint64_t byte_len = (uint64_t)cp_run * (unicode ? 2u : 1u);
			if (!doc_range_in_bounds(fc, byte_len, doc_size))
				continue;
			PieceSpan ps;
			ps.fc_start = fc;
			ps.fc_end = (uint64_t)fc + byte_len;
			ps.unicode = unicode;
			pieces.push_back(ps);
		}
	}

	size_t n_bte = (bte_len - 4) / 8;
	table_reader->seek(bte_offset + (n_bte + 1) * 4);
	std::vector<U32> pns(n_bte);
	for (size_t i = 0; i < n_bte; ++i)
		pns[i] = table_reader->readU32();

	std::set<std::pair<U32, U32> > seen_anchors;
	const size_t max_picf_bytes = kMaxDocEmbeddedImageBytes + kMaxDocPicfOverheadBytes;

	for (size_t bi = 0; bi < n_bte; ++bi)
	{
		U32 pn = pns[bi];
		uint64_t fkp_off = static_cast<uint64_t>(pn) * 512u;
		if (!doc_range_in_bounds(fkp_off, 512u, doc_size))
			continue;

		uint8_t page[512];
		reader->seek((U32)fkp_off);
		if (!reader->read(page, 512))
			continue;

		uint8_t crun = page[511];
		if (crun == 0 || 4u * (size_t)(crun + 1) + crun > 511u)
			continue;

		for (size_t r = 0; r < crun; ++r)
		{
			U32 run_fc_start = doc_read_u32_le(page + r * 4);
			U32 run_fc_end = doc_read_u32_le(page + (r + 1) * 4);
			if (run_fc_end <= run_fc_start)
				continue;

			uint8_t off_word = page[4u * (crun + 1) + r];
			if (off_word == 0)
				continue;

			size_t chpx_off = (size_t)off_word * 2u;
			if (chpx_off >= 511u)
				continue;
			uint8_t cb = page[chpx_off];
			if (chpx_off + 1u + cb > 511u)
				continue;

			bool has_pic_loc = false;
			U32 pic_loc = 0;
			bool f_spec = false;
			bool f_ole2 = false;
			bool f_data = false;

			const uint8_t* sprms = page + chpx_off + 1;
			for (size_t sp = 0; sp + 2 <= cb; )
			{
				uint16_t opcode = doc_read_u16_le(sprms + sp);
				sp += 2;
				size_t op_size = doc_sprm_operand_size(opcode, sprms + sp, cb - sp);
				if (sp + op_size > cb)
					break;
				if (opcode == 0x6A03 && op_size == 4)
				{
					pic_loc = doc_read_u32_le(sprms + sp);
					has_pic_loc = true;
				}
				else if (opcode == 0x0855 && op_size >= 1)
					f_spec = (sprms[sp] != 0);
				else if (opcode == 0x080A && op_size >= 1)
					f_ole2 = (sprms[sp] != 0);
				else if (opcode == 0x0806 && op_size >= 1)
					f_data = (sprms[sp] != 0);
				sp += op_size;
			}

			if (!has_pic_loc || !f_spec || f_ole2 || f_data)
				continue;
			if (!doc_range_in_bounds(pic_loc, 68u, data_size))
				continue;

			for (size_t pi = 0; pi < pieces.size(); ++pi)
			{
				const PieceSpan& ps = pieces[pi];
				uint64_t ov_start = std::max<uint64_t>(run_fc_start, ps.fc_start);
				uint64_t ov_end = std::min<uint64_t>(run_fc_end, ps.fc_end);
				if (ov_start >= ov_end || ov_end > doc_size)
					continue;
				if (ps.unicode && ((ov_start - ps.fc_start) & 1u))
					ov_start += 1;
				if (ov_start >= ov_end)
					continue;
				uint64_t scan_bytes64 = ov_end - ov_start;
				if (scan_bytes64 > 65536u)
					continue;
				size_t scan_bytes = static_cast<size_t>(scan_bytes64);

				std::vector<uint8_t> txt_buf(scan_bytes);
				reader->seek((U32)ov_start);
				if (!reader->read(txt_buf.data(), scan_bytes))
					continue;

				size_t step = ps.unicode ? 2u : 1u;
				for (size_t off = 0; off + step <= scan_bytes; off += step)
				{
					uint16_t ch = ps.unicode ? doc_read_u16_le(&txt_buf[off]) : txt_buf[off];
					if (ch != 0x0001)
						continue;

					U32 char_fc = (U32)(ov_start + off);
					if (!seen_anchors.insert(std::make_pair(char_fc, pic_loc)).second)
						continue;

					uint8_t hdr[68];
					data_reader->seek(pic_loc);
					if (!data_reader->read(hdr, 68))
						continue;
					uint32_t lcb = doc_read_u32_le(hdr);
					uint16_t cb_header = doc_read_u16_le(hdr + 4);
					if (cb_header < 68 || lcb < cb_header)
						continue;
					if (lcb > max_picf_bytes)
					{
						log_stream << "Skipping inline doc image PICF larger than 8 MB limit (" << lcb << " bytes).\n";
						continue;
					}

					uint64_t avail64 = data_size - pic_loc;
					size_t picf_len = (size_t)std::min<uint64_t>(lcb, avail64);
					if (picf_len <= cb_header)
						continue;

					std::vector<uint8_t> picf(picf_len);
					data_reader->seek(pic_loc);
					if (!data_reader->read(picf.data(), picf_len))
						continue;

					DocEmbeddedImage img;
					img.fc = char_fc;
					img.cp = 0;
					img.emitted = false;
					if (extract_raster_blip_from_picf(picf.data(), picf_len, log_stream, img.data, img.ext))
					{
						images.push_back(img);
						log_stream << "Extracted inline doc image at FC " << img.fc << " (Data offset " << pic_loc << "), size " << img.data.size() << " bytes.\n";
					}
				}
			}
		}
	}

	delete data_reader;
}

static bool parse_images(const Parser* parser, std::ostream& log_stream, std::vector<DocEmbeddedImage>& images)
{
	AbstractOLEStreamReader* reader = parser->m_storage->createStreamReader("WordDocument");
	if (!reader)
	{
		log_stream << "Error opening WordDocument stream for image extraction.\n";
		return false;
	}

	const Parser9x* parser9 = dynamic_cast<const Parser9x*>(parser);
	if (!parser9)
	{
		delete reader;
		return false;
	}

	AbstractOLEStreamReader* table_reader = parser->m_storage->createStreamReader(parser9->tableStream());
	if (!table_reader)
	{
		log_stream << "Error opening table stream for image extraction.\n";
		delete reader;
		return false;
	}

	parse_floating_images(parser, reader, table_reader, log_stream, images);
	parse_inline_images(parser, parser9, reader, table_reader, log_stream, images);

	std::stable_sort(images.begin(), images.end(), [](const DocEmbeddedImage& a, const DocEmbeddedImage& b) {
		return a.fc < b.fc;
	});
	for (size_t i = 0; i < images.size(); ++i)
		images[i].name = "word/media/image" + std::to_string(i + 1) + "." + images[i].ext;

	delete table_reader;
	delete reader;
	return true;
}

static std::string format_comment(const std::string& author, const std::string& text)
{
	std::string comment = "\n[[[COMMENT BY " + author + "]]]\n" + text;
	if (text.empty() || *text.rbegin() != '\n')
		comment += "\n";
	comment += "[[[---]]]\n";
	return comment;
}

static bool isEqSwitchBoundary(unsigned short c)
{
	return c == '(' || c == '\\' || c == ' ' || c == '\t';
}

static bool skipEqSwitchHeader(const UString& params, int start, int* out_paren_idx)
{
	int len = params.length();
	int j = start;
	if (j < len && !isEqSwitchBoundary(params[j].unicode()) &&
	    !(params[j].unicode() >= '0' && params[j].unicode() <= '9'))
		return false;
	bool expect_switch_name = false;
	while (j < len)
	{
		unsigned short c = params[j].unicode();
		if (c == '(')
		{
			*out_paren_idx = j;
			return true;
		}
		if (c == '\\')
		{
			expect_switch_name = true;
			++j;
			continue;
		}
		if (expect_switch_name && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
		{
			++j;
			continue;
		}
		if (c == ' ' || c == '\t' || (c >= '0' && c <= '9') || c == '-' || c == '+')
		{
			expect_switch_name = false;
			++j;
			continue;
		}
		break;
	}
	return false;
}

static bool splitBalancedEqArgs(const UString& params, int open_paren_idx, std::vector<UString>* out_args, int* out_end_idx)
{
	int len = params.length();
	int depth = 1;
	int arg_start = open_paren_idx + 1;
	int k = open_paren_idx + 1;
	bool q = false;
	for (; k < len && depth > 0; ++k)
	{
		unsigned short c = params[k].unicode();
		if (c == '\\' && k + 1 < len)
		{
			unsigned short next = params[k + 1].unicode();
			if (next == '\\' || next == '(' || next == ')' || next == ',' || next == '"')
			{
				++k;
				continue;
			}
		}
		if (c == '"')
			q = !q;
		else if (!q)
		{
			if (c == '(')
				++depth;
			else if (c == ')')
			{
				--depth;
				if (depth == 0)
				{
					out_args->push_back(params.substr(arg_start, k - arg_start));
					*out_end_idx = k;
					return true;
				}
			}
			else if (c == ',' && depth == 1)
			{
				out_args->push_back(params.substr(arg_start, k - arg_start));
				arg_start = k + 1;
			}
		}
	}
	if (arg_start < len)
		out_args->push_back(params.substr(arg_start, len - arg_start));
	*out_end_idx = len - 1;
	return false;
}

static UString trimEqSpaces(const UString& s)
{
	int start = 0;
	int end = s.length();
	while (start < end && (s[start].unicode() == ' ' || s[start].unicode() == '\t'))
		++start;
	while (end > start && (s[end - 1].unicode() == ' ' || s[end - 1].unicode() == '\t'))
		--end;
	return (end > start) ? s.substr(start, end - start) : UString();
}

static UString extractEqFieldText(const UString& params)
{
	// Extract readable text from Word EQ fields (including \o(\s\up 10(ruby),base) phonetic guides)
	int len = params.length();
	UString result;
	bool in_quotes = false;
	for (int i = 0; i < len; ++i)
	{
		unsigned short ch = params[i].unicode();
		if (ch == '\\' && i + 1 < len)
		{
			unsigned short next = params[i + 1].unicode();
			if (next == '\\' || next == '(' || next == ')' || next == ',' || next == '"')
			{
				result += UString(params[i + 1]);
				++i;
				continue;
			}
			if (!in_quotes && ((next >= 'a' && next <= 'z') || (next >= 'A' && next <= 'Z')))
			{
				int open_paren = -1;
				if (skipEqSwitchHeader(params, i + 2, &open_paren))
				{
					std::vector<UString> args;
					int end_idx = len - 1;
					splitBalancedEqArgs(params, open_paren, &args, &end_idx);
					const bool is_overstrike = (next == 'o' || next == 'O');
					const bool is_displace = (next == 'd' || next == 'D');
					UString extracted;
					if (!is_displace)
					{
						for (size_t a = 0; a < args.size(); ++a)
						{
							UString trimmed = trimEqSpaces(args[a]);
							if (trimmed.isEmpty())
								continue;
							if (is_overstrike && trimmed.length() >= 2 && trimmed[0].unicode() == '\\' &&
							    (trimmed[1].unicode() == 's' || trimmed[1].unicode() == 'S') &&
							    (trimmed.length() == 2 || isEqSwitchBoundary(trimmed[2].unicode())))
							{
								continue;
							}
							UString piece = trimEqSpaces(extractEqFieldText(trimmed));
							if (!piece.isEmpty())
							{
								if (!is_overstrike && !extracted.isEmpty())
									extracted += UString(" ");
								extracted += piece;
							}
						}
					}
					result += extracted;
					i = end_idx;
					continue;
				}
			}
		}
		if (ch == '"')
		{
			in_quotes = !in_quotes;
			continue;
		}
		result += UString(params[i]);
	}
	return trimEqSpaces(result);
}

namespace doctotext
{
	std::string extract_doc_eq_field_text(const std::string& utf8_params)
	{
		return ustring_to_string(extractEqFieldText(utf8_to_ustring(utf8_params)));
	}
}

class DocToTextTextHandler : public TextHandler
{
	private:
		const Parser* m_parser;
		UString* Text;
		CurrentState* m_curr_state;
		FormattingStyle m_formatting;
		bool m_verbose_logging;
		std::ostream* m_log_stream;
		bool m_comments_parsed;
		std::vector<Comment> m_comments;
		U32 m_prev_par_fc;
		doctotext::ImageParserCallback m_image_callback;
		void* m_image_user_data;
		bool m_images_parsed;
		std::vector<DocEmbeddedImage> m_images;

	public:
		DocToTextTextHandler(const Parser* parser, UString* text, CurrentState* curr_state,
				const FormattingStyle& formatting, bool verbose_logging, std::ostream& log_stream,
				doctotext::ImageParserCallback image_callback = NULL, void* image_user_data = NULL)
			: m_parser(parser), m_curr_state(curr_state), m_comments_parsed(false), m_prev_par_fc(0),
			  m_image_callback(image_callback), m_image_user_data(image_user_data), m_images_parsed(false)
		{
			Text = text;
			m_curr_state = curr_state;
			m_formatting = formatting;
			m_verbose_logging = verbose_logging;
			m_log_stream = &log_stream;
		}

		void sectionStart(SharedPtr<const Word97::SEP> sep)
		{
		}

		void sectionEnd()
		{
		}

		void pageBreak()
		{
		}

		void paragraphStart(SharedPtr<const ParagraphProperties>
			paragraphProperties)
		{
			if (((Parser9x*)m_parser)->m_currentParagraph->size() > 0)
			{
				U32 curr_par_fc = ((Parser9x*)m_parser)->m_currentParagraph->back().m_startFC;
				if (m_comments_parsed)
				{
					for (int i = 0; i < m_comments.size(); i++)
					if (m_comments[i].fc >= m_prev_par_fc && m_comments[i].fc < curr_par_fc)
						(*Text) += utf8_to_ustring(format_comment(m_comments[i].author, m_comments[i].text));
				}
				else
				{
					if (!parse_comments(m_parser, *m_log_stream, m_comments))
					{
						*m_log_stream << "Parsing comments failed.\n";
						m_comments.clear();
					}
					m_comments_parsed = true;
				}

				if (m_image_callback && !m_curr_state->header_footer.in_header && !m_curr_state->header_footer.in_footer)
				{
					if (!m_images_parsed)
					{
						parse_images(m_parser, *m_log_stream, m_images);
						m_images_parsed = true;
					}
					for (size_t i = 0; i < m_images.size(); i++)
					{
						if (!m_images[i].emitted && m_images[i].fc <= curr_par_fc)
						{
							std::string parsed = m_image_callback(m_images[i].name, m_images[i].data.data(), m_images[i].data.size(), m_image_user_data);
							if (!parsed.empty())
							{
								if ((*Text).length() > 0 && (*Text)[(*Text).length() - 1].unicode() != '\n')
									(*Text) += UString("\n");
								(*Text) += utf8_to_ustring(parsed);
								(*Text) += UString("\n");
							}
							m_images[i].emitted = true;
						}
					}
				}
			}
			if (m_curr_state->table.in_table && (!paragraphProperties->pap().fInTable))
			{
				m_curr_state->table.in_table = false;
				(*Text) += utf8_to_ustring(formatTable(m_curr_state->table.rows, m_formatting));
				m_curr_state->table.rows.clear();
			}
		}

		void paragraphEnd()
		{
			if (m_curr_state->table.in_table)
				m_curr_state->table.curr_cell_text += "\n";
			else if (m_curr_state->header_footer.in_header)
				m_curr_state->header_footer.header += UString("\n");
			else if (m_curr_state->header_footer.in_footer)
				m_curr_state->header_footer.footer += UString("\n");
			else
				(*Text) += UString("\n");
			m_prev_par_fc = ((Parser9x*)m_parser)->m_currentParagraph->back().m_startFC;
		}

		void runOfText (const UString &text, SharedPtr< const Word97::CHP > chp)
		{
			if (m_curr_state->field_part == FIELD_PART_PARAMS)
				m_curr_state->field_params += text;
			else if (m_curr_state->field_part == FIELD_PART_VALUE)
				m_curr_state->field_value += text;
			else if (m_curr_state->table.in_table)
				m_curr_state->table.curr_cell_text += ustring_to_string(text);
			else if (m_curr_state->header_footer.in_header)
				m_curr_state->header_footer.header += text;
			else if (m_curr_state->header_footer.in_footer)
				m_curr_state->header_footer.footer += text;
			else
				(*Text) += text;
		}

		void specialCharacter(SpecialCharacter character,
			SharedPtr<const Word97::CHP> chp)
		{
		}

		void footnoteFound (FootnoteData::Type type, UChar character,
			SharedPtr<const Word97::CHP> chp,
			const FootnoteFunctor &parseFootnote)
		{
		}

		void footnoteAutoNumber(SharedPtr<const Word97::CHP> chp)
		{
		}

		void fieldStart(const FLD *fld,
			SharedPtr<const Word97::CHP> chp)
		{
			m_curr_state->field_type = (FieldType)fld->flt;
			m_curr_state->field_part = FIELD_PART_PARAMS;
			switch (fld->flt)
			{
				case FLT_EMBED:
					if (m_verbose_logging)
						*m_log_stream << "Embedded OLE object reference found.\n";
					if (m_curr_state->obj_texts_iter == m_curr_state->obj_texts.end())
						*m_log_stream << "Unexpected OLE object reference.\n";
					else
					{
						(*Text) += utf8_to_ustring(*m_curr_state->obj_texts_iter);
						m_curr_state->obj_texts_iter++;
					}
					break;
				default:
					m_curr_state->field_params = "";
					m_curr_state->field_value = "";
			}
		}

		void fieldSeparator(const FLD* fld,
			SharedPtr<const Word97::CHP> chp)
		{
			m_curr_state->field_part = FIELD_PART_VALUE;
		}

		void fieldEnd(const FLD* fld,
			SharedPtr<const Word97::CHP> chp)
		{
			UString params = m_curr_state->field_params;
			int i = 0;
			while (i < params.length() && (params[i] == ' ' || params[i] == '\t')) i++;
			UString field_type;
			while (i < params.length() && params[i] != ' ' && params[i] != '\t' && params[i] != '\\')
			{
				field_type += UString(params[i]);
				i++;
			}
			while (i < params.length() && (params[i] == ' ' || params[i] == '\t')) i++;
			params = params.substr(i);
			UString res_text;
			switch (m_curr_state->field_type)
			{
				case FLT_FILLIN:
					res_text = params + UString(" ") + m_curr_state->field_value;
					break;
				case FLT_EMBED:
					break;
				case FLT_EQ:
				{
					UString trimmed_val = trimEqSpaces(m_curr_state->field_value);
					res_text = !trimmed_val.isEmpty()
						? m_curr_state->field_value
						: extractEqFieldText(params);
					break;
				}
				case FLT_HYPERLINK:
					if (params[0] == '"')
					{
						UString hyperlink_url;
						for (i = 1; i < params.length() && params[i] != '"'; i++)
							hyperlink_url += UString(params[i]);
						res_text = UString(formatUrl(ustring_to_string(hyperlink_url), ustring_to_string(m_curr_state->field_value), m_formatting).c_str());
					}
					else
						res_text = params + UString(" ") + m_curr_state->field_value;
					break;
				default:
					res_text = m_curr_state->field_value;
			}
			m_curr_state->field_type = FLT_NONE;
			m_curr_state->field_part = FIELD_PART_NONE;
			m_curr_state->field_params = "";
			m_curr_state->field_value = "";
			if (m_curr_state->table.in_table)
				m_curr_state->table.curr_cell_text += ustring_to_string(res_text);
			else if (m_curr_state->header_footer.in_header)
				m_curr_state->header_footer.header += res_text;
			else if (m_curr_state->header_footer.in_footer)
				m_curr_state->header_footer.footer += res_text;
			else
				(*Text) += res_text;
		}

		void endOfDocument()
		{
			if (m_comments_parsed)
				for (int i = 0; i < m_comments.size(); i++)
					if (m_comments[i].fc >= m_prev_par_fc)
						(*Text) += utf8_to_ustring(format_comment(m_comments[i].author, m_comments[i].text));

			if (m_image_callback)
			{
				if (!m_images_parsed)
				{
					parse_images(m_parser, *m_log_stream, m_images);
					m_images_parsed = true;
				}
				for (size_t i = 0; i < m_images.size(); i++)
				{
					if (!m_images[i].emitted)
					{
						std::string parsed = m_image_callback(m_images[i].name, m_images[i].data.data(), m_images[i].data.size(), m_image_user_data);
						if (!parsed.empty())
						{
							if ((*Text).length() > 0 && (*Text)[(*Text).length() - 1].unicode() != '\n')
								(*Text) += UString("\n");
							(*Text) += utf8_to_ustring(parsed);
							(*Text) += UString("\n");
						}
						m_images[i].emitted = true;
					}
				}
			}
		}
};

class DocToTextTableHandler : public TableHandler
{
	private:
		UString* Text;
		CurrentTable* m_curr_table;

	public:
		DocToTextTableHandler(UString* text, CurrentTable* curr_table)
		{
			Text = text;
			m_curr_table = curr_table;
		}

		void tableRowStart(SharedPtr<const Word97::TAP> tap)
		{
			m_curr_table->in_table = true;
		}

		void tableRowEnd()
		{
			m_curr_table->rows.push_back(m_curr_table->curr_row_cells);
			m_curr_table->curr_row_cells.clear();
		}

		void tableCellStart()
		{
		}

		void tableCellEnd()
		{
			m_curr_table->curr_row_cells.push_back(m_curr_table->curr_cell_text);
			m_curr_table->curr_cell_text = "";
		}
};

class DocToTextSubDocumentHandler : public SubDocumentHandler
{
	private:
		CurrentHeaderFooter* m_curr_header_footer;
	
	public:
		DocToTextSubDocumentHandler(CurrentHeaderFooter* curr_header_footer)
			: m_curr_header_footer(curr_header_footer)
		{
		}

		virtual void headerStart(HeaderData::Type type)
		{
			switch (type)
			{
				case HeaderData::HeaderOdd:
				case HeaderData::HeaderEven:
				case HeaderData::HeaderFirst:
					m_curr_header_footer->in_header = true;
					break;
				case HeaderData::FooterOdd:
				case HeaderData::FooterEven:
				case HeaderData::FooterFirst:
					m_curr_header_footer->in_footer = true;
					break;
			}
		}

		virtual void headerEnd()
		{
			m_curr_header_footer->in_header = false;
			m_curr_header_footer->in_footer = false;
		}
};

struct DOCParser::Implementation
{
	bool m_error;
	bool m_encrypted;
	bool m_has_password;
	std::string m_password;
	const char* m_buffer;
	size_t m_buffer_size;
	std::string m_file_name;
	bool m_verbose_logging;
	std::ostream* m_log_stream;
	std::streambuf* m_cerr_buf_backup;
	doctotext::ImageParserCallback m_image_callback;
	void* m_image_user_data;

	void modifyCerr()
	{
		if (m_verbose_logging)
		{
			if (m_log_stream != &std::cerr)
				m_cerr_buf_backup = std::cerr.rdbuf(m_log_stream->rdbuf());
		}
		else
			std::cerr.setstate(std::ios::failbit);
	}

	void restoreCerr()
	{
		if (m_verbose_logging)
		{
			if (m_log_stream != &std::cerr)
				std::cerr.rdbuf(m_cerr_buf_backup);
		}
		else
			std::cerr.clear();
	}
};

DOCParser::DOCParser(const std::string& file_name)
{
    impl = NULL;
    try {
        impl = new Implementation();
        impl->m_error = false;
        impl->m_encrypted = false;
        impl->m_has_password = false;
        impl->m_file_name = file_name;
        impl->m_verbose_logging = false;
        impl->m_log_stream = &std::cerr;
        impl->m_buffer = NULL;
        impl->m_buffer_size = 0;
        impl->m_image_callback = NULL;
        impl->m_image_user_data = NULL;
    } catch (std::bad_alloc &ba) {
        if (impl) {
            delete impl;
            impl = NULL;
        }
        throw;
    }
}

DOCParser::DOCParser(const char *buffer, size_t size)
{
    impl = NULL;
    try {
        impl = new Implementation();
        impl->m_error = false;
        impl->m_encrypted = false;
        impl->m_has_password = false;
        impl->m_file_name = "Memory buffer";
        impl->m_verbose_logging = false;
        impl->m_log_stream = &std::cerr;
        impl->m_buffer = buffer;
        impl->m_buffer_size = size;
        impl->m_image_callback = NULL;
        impl->m_image_user_data = NULL;
    } catch (std::bad_alloc &ba) {
        if (impl) {
            delete impl;
            impl = NULL;
        }
        throw;
    }
}

DOCParser::~DOCParser()
{
    if (impl) {
        delete impl;
        impl = NULL;
    }
}

void DOCParser::setImageParserCallback(doctotext::ImageParserCallback callback, void* user_data)
{
	impl->m_image_callback = callback;
	impl->m_image_user_data = user_data;
}

void DOCParser::setVerboseLogging(bool verbose)
{
	impl->m_verbose_logging = verbose;
}

void DOCParser::setLogStream(std::ostream& log_stream)
{
	impl->m_log_stream = &log_stream;
}

void DOCParser::setPassword(const std::string& password)
{
	impl->m_password = password;
	impl->m_has_password = true;
}

namespace
{
	class NonOwningOLEStorageView : public wvWare::AbstractOLEStorage
	{
		private:
			ThreadSafeOLEStorage& m_storage;
		public:
			explicit NonOwningOLEStorageView(ThreadSafeOLEStorage& storage) : m_storage(storage) {}
			bool isValid() const { return m_storage.isValid(); }
			bool open(Mode mode) { return m_storage.open(mode); }
			void close() {}
			std::string name() const { return m_storage.name(); }
			bool readDirectFromBuffer(unsigned char* buf, int size, int offset)
			{
				return m_storage.readDirectFromBuffer(buf, size, offset);
			}
			wvWare::AbstractOLEStreamReader* createStreamReader(const std::string& stream)
			{
				return m_storage.createStreamReader(stream);
			}
		private:
			void streamDestroyed(wvWare::OLEStream*) {}
	};

	bool readFullOleStream(ThreadSafeOLEStorage& storage, const std::string& name, size_t max_bytes, std::vector<uint8_t>& out)
	{
		out.clear();
		AbstractOLEStreamReader* r = storage.createStreamReader(name);
		if (!r)
			return false;
		size_t sz = r->size();
		if (sz == 0 || sz > max_bytes)
		{
			delete r;
			return false;
		}
		out.resize(sz);
		bool ok = r->read(&out[0], sz);
		delete r;
		if (!ok)
			out.clear();
		return ok;
	}

	class DecryptedDocOLEStorageView : public wvWare::AbstractOLEStorage
	{
		private:
			ThreadSafeOLEStorage& m_storage;
			std::string m_tbl_name;
			std::vector<uint8_t> m_wd;
			std::vector<uint8_t> m_tbl;
			std::vector<uint8_t> m_data;

		public:
			DecryptedDocOLEStorageView(ThreadSafeOLEStorage& storage,
			                           const std::string& tbl_name,
			                           std::vector<uint8_t> wd,
			                           std::vector<uint8_t> tbl,
			                           std::vector<uint8_t> data)
				: m_storage(storage),
				  m_tbl_name(tbl_name),
				  m_wd(std::move(wd)),
				  m_tbl(std::move(tbl)),
				  m_data(std::move(data))
			{
			}
			bool isValid() const { return m_storage.isValid(); }
			bool open(Mode mode) { return m_storage.open(mode); }
			void close() {}
			std::string name() const { return m_storage.name(); }
			bool readDirectFromBuffer(unsigned char* buf, int size, int offset)
			{
				return m_storage.readDirectFromBuffer(buf, size, offset);
			}
			wvWare::AbstractOLEStreamReader* createStreamReader(const std::string& stream)
			{
				if (stream == "WordDocument" && !m_wd.empty())
					return new MemoryOLEStreamReader(this, &m_wd[0], m_wd.size());
				if (stream == m_tbl_name && !m_tbl.empty())
					return new MemoryOLEStreamReader(this, &m_tbl[0], m_tbl.size());
				if (stream == "Data" && !m_data.empty())
					return new MemoryOLEStreamReader(this, &m_data[0], m_data.size());
				return m_storage.createStreamReader(stream);
			}
		private:
			void streamDestroyed(wvWare::OLEStream*) {}
	};

	bool buildDecryptedDocStorageView(ThreadSafeOLEStorage& storage,
	                                  const std::string& password,
	                                  std::unique_ptr<DecryptedDocOLEStorageView>& out_view)
	{
		static const size_t kMaxDocStreamBytes = 128ULL * 1024ULL * 1024ULL;
		std::vector<uint8_t> wd_raw;
		if (!readFullOleStream(storage, "WordDocument", kMaxDocStreamBytes, wd_raw) || wd_raw.size() < 68)
			return false;

		if ((wd_raw[11] & 0x80) != 0) // FibBase.fObfuscation (Word 95 XOR) not supported here
			return false;

		const std::string tbl_name = (wd_raw[11] & 0x02) ? "1Table" : "0Table";
		std::vector<uint8_t> tbl_raw;
		if (!readFullOleStream(storage, tbl_name, kMaxDocStreamBytes, tbl_raw) || tbl_raw.size() < 44)
			return false;

		BinaryOfficeCipher cipher;
		if (!cipher.initFromHeaderBlob(&tbl_raw[0], tbl_raw.size(), password))
			return false;

		std::vector<uint8_t> wd_dec(wd_raw.size());
		if (!cipher.decryptChunkedStream(512, &wd_raw[0], wd_raw.size(), &wd_dec[0]))
			return false;
		// Preserve unencrypted 68-byte FibBase prefix and clear fEncrypted flag for wv2
		memcpy(&wd_dec[0], &wd_raw[0], 68);
		wd_dec[11] &= static_cast<uint8_t>(~0x01u);

		std::vector<uint8_t> tbl_dec(tbl_raw.size());
		if (!cipher.decryptChunkedStream(512, &tbl_raw[0], tbl_raw.size(), &tbl_dec[0]))
			return false;

		std::vector<uint8_t> data_raw;
		std::vector<uint8_t> data_dec;
		if (readFullOleStream(storage, "Data", kMaxDocStreamBytes, data_raw))
		{
			data_dec.resize(data_raw.size());
			if (!cipher.decryptChunkedStream(512, &data_raw[0], data_raw.size(), &data_dec[0]))
				data_dec.clear();
		}

		out_view.reset(new DecryptedDocOLEStorageView(
			storage, tbl_name, std::move(wd_dec), std::move(tbl_dec), std::move(data_dec)));
		return true;
	}
}

bool DOCParser::isDOC()
{
	impl->m_error = false;
	impl->m_encrypted = false;
	FILE* f = NULL;
	if (!impl->m_buffer)
		f = fopen(impl->m_file_name.c_str(), "r");
	if (f == NULL && !impl->m_buffer)
	{
		*impl->m_log_stream << "Error opening file " << impl->m_file_name << ".\n";
		impl->m_error = true;
		return false;
	}
	if (f)
		fclose(f);
	std::unique_ptr<ThreadSafeOLEStorage> storage;
	if (impl->m_buffer)
		storage.reset(new ThreadSafeOLEStorage(impl->m_buffer, impl->m_buffer_size));
	else
		storage.reset(new ThreadSafeOLEStorage(impl->m_file_name));
	if (!storage->isValid())
	{
		*impl->m_log_stream << "Creating parser failed.\n";
		return false;
	}
	if (is_encrypted_doc_ole(*storage))
	{
		impl->m_encrypted = true;
		return true;
	}
	impl->modifyCerr();
	// ParserFactory expects heap-allocated AbstractOLEStorage; wrap storage without transferring
	// FileStream/FILE* ownership so non-DOC/corrupt OLE2 paths never leak OS file handles.
	SharedPtr<Parser> parser = ParserFactory::createParser(new NonOwningOLEStorageView(*storage));
	impl->restoreCerr();
	if (!parser || !parser->isOk())
	{
		*impl->m_log_stream << "Creating parser failed.\n";
		return false;
	}
	return true;
}

void DOCParser::getLinks(std::vector<Link>& links)
{
	#warning TODO: Implement this functionality.
}

std::string DOCParser::plainText(const FormattingStyle& formatting)
{
	impl->m_error = false;
	impl->m_encrypted = false;
	if (impl->m_verbose_logging)
		*impl->m_log_stream << "Opening " << impl->m_file_name << " as OLE file to parse all embedded objects in supported formats.\n";
	std::unique_ptr<ThreadSafeOLEStorage> storage;
	if (impl->m_buffer)
		storage.reset(new ThreadSafeOLEStorage(impl->m_buffer, impl->m_buffer_size));
	else
		storage.reset(new ThreadSafeOLEStorage(impl->m_file_name));
	if (!storage->isValid())
	{
		*impl->m_log_stream << "Error opening " << impl->m_file_name << " as OLE file.\n";
		impl->m_error = true;
		return "";
	}
	return plainText(*storage, formatting);
}

std::string DOCParser::plainText(ThreadSafeOLEStorage& storage, const FormattingStyle& formatting)
{
	impl->m_error = false;
	impl->m_encrypted = false;
	if (!storage.isValid())
	{
		*impl->m_log_stream << "Error opening " << impl->m_file_name << " as OLE file.\n";
		impl->m_error = true;
		return "";
	}
	std::unique_ptr<wvWare::AbstractOLEStorage> wv2_storage;
	if (is_encrypted_doc_ole(storage))
	{
		if (!impl->m_has_password)
		{
			*impl->m_log_stream << "DOC file is encrypted and requires a password.\n";
			impl->m_encrypted = true;
			impl->m_error = true;
			return "";
		}
		std::unique_ptr<DecryptedDocOLEStorageView> dec_view;
		if (!buildDecryptedDocStorageView(storage, impl->m_password, dec_view))
		{
			*impl->m_log_stream << "Failed to decrypt DOC file with supplied password.\n";
			impl->m_encrypted = true;
			impl->m_error = true;
			return "";
		}
		wv2_storage.reset(dec_view.release());
	}
	else
	{
		wv2_storage.reset(new NonOwningOLEStorageView(storage));
	}
	CurrentState curr_state;
	doctotext::EmbeddedExtractionContext root_ctx;
	root_ctx.formatting = formatting;
	root_ctx.verbose_logging = impl->m_verbose_logging;
	root_ctx.log_stream = impl->m_log_stream;
	root_ctx.image_callback = impl->m_image_callback;
	root_ctx.image_user_data = impl->m_image_user_data;
	root_ctx.has_password = impl->m_has_password;
	root_ctx.password = impl->m_password;
	doctotext::EmbeddedExtractionContext::ScopedContext tls_scope(root_ctx);
	doctotext::EmbeddedExtractionContext& embed_ctx = tls_scope.context();

	if (formatting.parse_embedded_files && storage.enterDirectory("ObjectPool"))
	{
		if (impl->m_verbose_logging)
			*impl->m_log_stream << "ObjectPool found, embedded OLE objects probably exist.\n";
		std::vector<std::string> obj_list;
		if (!storage.getStreamsAndStoragesList(obj_list))
		{
			*impl->m_log_stream << storage.getLastError() << "\n";
			storage.leaveDirectory();
			impl->m_error = true;
			return "";
		}
		for (size_t i = 0; i < obj_list.size(); ++i)
		{
			if (impl->m_verbose_logging)
				*impl->m_log_stream << "OLE object entry found: " << obj_list[i] << "\n";
			std::string obj_text;
			if (storage.enterDirectory(obj_list[i]))
			{
				std::vector<std::string> inner_list;
				if (!storage.getStreamsAndStoragesList(inner_list))
				{
					*impl->m_log_stream << storage.getLastError() << "\n";
					storage.leaveDirectory();
					storage.leaveDirectory();
					impl->m_error = true;
					return "";
				}
				if (find(inner_list.begin(), inner_list.end(), "Workbook") != inner_list.end())
				{
					*impl->m_log_stream << "Embedded MS Excel workbook detected.\n";
					*impl->m_log_stream << "Using XLS parser.\n";
				}
				doctotext::extractFromOLEStorage(storage, obj_list[i], embed_ctx, obj_text);
				storage.leaveDirectory();
			}
			curr_state.obj_texts.push_back(obj_text);
		}
		storage.leaveDirectory();
	}
	else
	{
		if (impl->m_verbose_logging)
			*impl->m_log_stream << "No ObjectPool found, embedded OLE objects probably do not exist.\n";
	}
	curr_state.obj_texts_iter = curr_state.obj_texts.begin();
	impl->modifyCerr();
	//wv2 ParserFactory owns and deletes the AbstractOLEStorage wrapper we allocate here.
	SharedPtr<Parser> parser = ParserFactory::createParser(wv2_storage.release());
	impl->restoreCerr();
	if (!parser || !parser->isOk())
	{
		*impl->m_log_stream << "Creating parser failed.\n";
		impl->m_error = true;
		return "";
	}
	UString text;
	DocToTextTextHandler text_handler(parser, &text, &curr_state, formatting,
		impl->m_verbose_logging, *impl->m_log_stream,
		impl->m_image_callback, impl->m_image_user_data);
	parser->setTextHandler(&text_handler);
	DocToTextTableHandler table_handler(&text, &curr_state.table);
	parser->setTableHandler(&table_handler);
	DocToTextSubDocumentHandler sub_document_handler(&curr_state.header_footer);
	parser->setSubDocumentHandler(&sub_document_handler);
	impl->modifyCerr();
	bool res = parser->parse();
	impl->restoreCerr();
	if (!res)
	{
		*impl->m_log_stream << "Parsing document failed.\n";
		impl->m_error = true;
		return "";
	}
	text_handler.endOfDocument();
	while (curr_state.obj_texts_iter != curr_state.obj_texts.end())
	{
		if (!curr_state.obj_texts_iter->empty())
		{
			if (!text.isEmpty() && text[text.length() - 1] != '\n')
				text += UString("\n");
			text += utf8_to_ustring(*curr_state.obj_texts_iter);
		}
		++curr_state.obj_texts_iter;
	}
	if (curr_state.header_footer.header != "")
		text = curr_state.header_footer.header + UString("\n") + text;
	if (curr_state.header_footer.footer != "")
		text += UString("\n") + curr_state.header_footer.footer;
	std::string s = ustring_to_string(text);
	// 0x0b character (vertical tab) is used as no-breaking carraige return.
	std::replace(s.begin(), s.end(), '\x0b', '\n');
	return s;
}

Metadata DOCParser::metaData()
{
	impl->m_error = false;
	impl->m_encrypted = false;
	Metadata meta;
	ThreadSafeOLEStorage* storage = NULL;
	if (impl->m_buffer)
		storage = new ThreadSafeOLEStorage(impl->m_buffer, impl->m_buffer_size);
	else
		storage = new ThreadSafeOLEStorage(impl->m_file_name);
	if (storage->isValid() && is_encrypted_doc_ole(*storage))
	{
		impl->m_encrypted = true;
		impl->m_error = true;
		delete storage;
		return meta;
	}
	impl->m_error = !parse_oshared_summary_info(*storage, *impl->m_log_stream, meta);
	delete storage;
	return meta;
}

bool DOCParser::error()
{
	return impl->m_error;
}

bool DOCParser::encrypted()
{
	return impl->m_encrypted;
}
