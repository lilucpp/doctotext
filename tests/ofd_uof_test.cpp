#include "../build/doctotext_c_api.h"
#include "../build/formatting_style.h"
#include "../build/metadata.h"
#include "../build/plain_text_extractor.h"
#include "../src/uof_parser.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>
#define ENABLE_SM4_OFB
#define ENABLE_SM4_CFB
extern "C" {
#include "gmssl/sm3.h"
#include "gmssl/sm4.h"
}

using namespace doctotext;

static void push_u16_le(std::string& dst, uint16_t v)
{
	dst.push_back(static_cast<char>(v & 0xFF));
	dst.push_back(static_cast<char>((v >> 8) & 0xFF));
}

static void push_u32_le(std::string& dst, uint32_t v)
{
	dst.push_back(static_cast<char>(v & 0xFF));
	dst.push_back(static_cast<char>((v >> 8) & 0xFF));
	dst.push_back(static_cast<char>((v >> 16) & 0xFF));
	dst.push_back(static_cast<char>((v >> 24) & 0xFF));
}

struct ZipCryptoState
{
	uint32_t keys[3];
	const z_crc_t* crc_tab;

	explicit ZipCryptoState(const char* password)
	{
		keys[0] = 305419896UL;
		keys[1] = 591751049UL;
		keys[2] = 878082192UL;
		crc_tab = get_crc_table();
		if (password)
		{
			for (size_t i = 0; password[i] != '\0'; ++i)
				updateKeys(static_cast<uint8_t>(password[i]));
		}
	}

	uint32_t crc32Byte(uint32_t c, uint8_t b) const
	{
		return static_cast<uint32_t>(crc_tab[(c ^ b) & 0xFFU] ^ (c >> 8));
	}

	void updateKeys(uint8_t c)
	{
		keys[0] = crc32Byte(keys[0], c);
		keys[1] = (keys[1] + (keys[0] & 0xFFU)) * 134775813UL + 1UL;
		keys[2] = crc32Byte(keys[2], static_cast<uint8_t>(keys[1] >> 24));
	}

	uint8_t decryptByte() const
	{
		uint16_t temp = static_cast<uint16_t>((keys[2] & 0xFFFFU) | 2U);
		return static_cast<uint8_t>((temp * (temp ^ 1U)) >> 8);
	}

	std::string encryptPayload(const std::string& plain, uint32_t crc)
	{
		std::string enc;
		enc.reserve(12 + plain.size());
		// Deterministic 12-byte ZipCrypto header ending with high byte of CRC32
		uint8_t hdr[12];
		for (int i = 0; i < 11; ++i)
			hdr[i] = static_cast<uint8_t>(0x11 + i * 7);
		hdr[11] = static_cast<uint8_t>((crc >> 24) & 0xFFU);
		for (int i = 0; i < 12; ++i)
		{
			uint8_t t = decryptByte();
			updateKeys(hdr[i]);
			enc.push_back(static_cast<char>(hdr[i] ^ t));
		}
		for (size_t i = 0; i < plain.size(); ++i)
		{
			uint8_t c = static_cast<uint8_t>(plain[i]);
			uint8_t t = decryptByte();
			updateKeys(c);
			enc.push_back(static_cast<char>(c ^ t));
		}
		return enc;
	}
};

static bool deflate_repeated_byte(char fill, size_t total_len, std::string& out_comp, uint32_t& out_crc)
{
	z_stream zs;
	std::memset(&zs, 0, sizeof(zs));
	if (deflateInit2(&zs, Z_BEST_SPEED, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
		return false;
	std::string chunk(65536, fill);
	out_crc = static_cast<uint32_t>(crc32(0L, Z_NULL, 0));
	size_t remaining = total_len;
	char buf[16384];
	int ret = Z_OK;
	while (remaining > 0 || ret != Z_STREAM_END)
	{
		size_t n = remaining > chunk.size() ? chunk.size() : remaining;
		if (n > 0)
		{
			out_crc = static_cast<uint32_t>(crc32(out_crc, reinterpret_cast<const Bytef*>(chunk.data()), static_cast<uInt>(n)));
			remaining -= n;
		}
		int flush = (remaining == 0) ? Z_FINISH : Z_NO_FLUSH;
		zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(chunk.data()));
		zs.avail_in = static_cast<uInt>(n);
		do
		{
			zs.next_out = reinterpret_cast<Bytef*>(buf);
			zs.avail_out = sizeof(buf);
			ret = deflate(&zs, flush);
			size_t have = sizeof(buf) - zs.avail_out;
			if (have > 0)
				out_comp.append(buf, have);
		}
		while (zs.avail_out == 0);
	}
	deflateEnd(&zs);
	return ret == Z_STREAM_END;
}

struct ZipBuildEntry
{
	std::string name;
	std::string payload; // raw plain (when !precompressed) or pre-deflated payload
	uint32_t uncompressed_size;
	uint32_t crc;
	uint16_t method;
	bool precompressed;
};

static std::string build_zip_custom(const std::vector<ZipBuildEntry>& entries,
                                    const char* password = NULL)
{
	std::string out;
	std::string central_dir;
	std::vector<uint32_t> local_offsets(entries.size(), 0);
	const uint16_t gp_flag = password ? 0x0001 : 0x0000;

	for (size_t i = 0; i < entries.size(); ++i)
	{
		const std::string& name = entries[i].name;
		std::string comp = entries[i].payload;
		uint32_t crc = entries[i].crc;
		uint32_t orig_sz = entries[i].uncompressed_size;
		uint16_t method = entries[i].method;
		if (!entries[i].precompressed)
		{
			orig_sz = static_cast<uint32_t>(comp.size());
			crc = static_cast<uint32_t>(crc32(0L, reinterpret_cast<const Bytef*>(comp.data()), static_cast<uInt>(comp.size())));
		}
		std::string payload = comp;
		if (password)
		{
			ZipCryptoState zc(password);
			payload = zc.encryptPayload(comp, crc);
		}
		local_offsets[i] = static_cast<uint32_t>(out.size());

		push_u32_le(out, 0x04034B50);
		push_u16_le(out, 20);
		push_u16_le(out, gp_flag);
		push_u16_le(out, method);
		push_u16_le(out, 0);
		push_u16_le(out, 0);
		push_u32_le(out, crc);
		push_u32_le(out, static_cast<uint32_t>(payload.size()));
		push_u32_le(out, orig_sz);
		push_u16_le(out, static_cast<uint16_t>(name.size()));
		push_u16_le(out, 0);
		out += name;
		out += payload;

		push_u32_le(central_dir, 0x02014B50);
		push_u16_le(central_dir, 20);
		push_u16_le(central_dir, 20);
		push_u16_le(central_dir, gp_flag);
		push_u16_le(central_dir, method);
		push_u16_le(central_dir, 0);
		push_u16_le(central_dir, 0);
		push_u32_le(central_dir, crc);
		push_u32_le(central_dir, static_cast<uint32_t>(payload.size()));
		push_u32_le(central_dir, orig_sz);
		push_u16_le(central_dir, static_cast<uint16_t>(name.size()));
		push_u16_le(central_dir, 0);
		push_u16_le(central_dir, 0);
		push_u16_le(central_dir, 0);
		push_u16_le(central_dir, 0);
		push_u32_le(central_dir, 0);
		push_u32_le(central_dir, local_offsets[i]);
		central_dir += name;
	}

	uint32_t cd_offset = static_cast<uint32_t>(out.size());
	out += central_dir;
	push_u32_le(out, 0x06054B50);
	push_u16_le(out, 0);
	push_u16_le(out, 0);
	push_u16_le(out, static_cast<uint16_t>(entries.size()));
	push_u16_le(out, static_cast<uint16_t>(entries.size()));
	push_u32_le(out, static_cast<uint32_t>(central_dir.size()));
	push_u32_le(out, cd_offset);
	push_u16_le(out, 0);
	return out;
}

static std::string build_zip_from_entries(const std::vector<std::pair<std::string, std::string> >& entries,
                                          const char* password = NULL)
{
	std::vector<ZipBuildEntry> custom(entries.size());
	for (size_t i = 0; i < entries.size(); ++i)
	{
		custom[i].name = entries[i].first;
		custom[i].payload = entries[i].second;
		custom[i].uncompressed_size = static_cast<uint32_t>(entries[i].second.size());
		custom[i].crc = 0;
		custom[i].method = 0;
		custom[i].precompressed = false;
	}
	return build_zip_custom(custom, password);
}

static bool write_temp_file(const std::string& path, const std::string& data)
{
	FILE* f = std::fopen(path.c_str(), "wb");
	if (!f)
		return false;
	size_t w = std::fwrite(data.data(), 1, data.size(), f);
	std::fclose(f);
	return w == data.size();
}

static const char* DOCTOTEXT_CALL test_image_cb(const char* name, const char* buf, size_t sz, void* user_data)
{
	static std::string last;
	int* calls = static_cast<int*>(user_data);
	++(*calls);
	last = std::string("[IMG:") + (name ? name : "") + ":" + std::to_string(sz) + "]";
	return last.c_str();
}

static const char* DOCTOTEXT_CALL test_pw_cb(const char* hint, int idx, void* user_data)
{
	(void)hint;
	(void)user_data;
	static const char* cands[] = {"wrong1", "secret123", NULL};
	if (idx < 0 || idx >= 2)
		return NULL;
	return cands[idx];
}

static int assert_true(bool cond, const char* msg)
{
	if (!cond)
	{
		std::cerr << "FAIL: " << msg << "\n";
		return 0;
	}
	return 1;
}

static std::string build_rich_ofd()
{
	std::vector<std::pair<std::string, std::string> > e;
	e.push_back(std::make_pair("OFD.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" Version=\"1.1\" DocType=\"OFD\">"
		"  <ofd:DocBody>"
		"    <ofd:DocInfo>"
		"      <ofd:Title>OFD_TEST_TITLE</ofd:Title>"
		"      <ofd:Author>TesterLi</ofd:Author>"
		"      <ofd:CreationDate>2025-4-9</ofd:CreationDate>"
		"      <ofd:CustomDatas><ofd:CustomData Name=\"Dept\">Security</ofd:CustomData></ofd:CustomDatas>"
		"    </ofd:DocInfo>"
		"    <ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot>"
		"  </ofd:DocBody>"
		"</ofd:OFD>"));
	e.push_back(std::make_pair("Doc_0/Document.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Document xmlns:ofd=\"http://www.ofdspec.org/2016\">"
		"  <ofd:CommonData>"
		"    <ofd:PublicRes>PublicRes.xml</ofd:PublicRes>"
		"    <ofd:TemplatePage ID=\"90\" BaseLoc=\"Temps/Temp_0/Content.xml\"/>"
		"  </ofd:CommonData>"
		"  <ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages>"
		"  <ofd:Outlines><ofd:OutlineElem Title=\"OutlineChapter1\"/></ofd:Outlines>"
		"  <ofd:Bookmarks><ofd:Bookmark Name=\"UserBookmarkA\"/></ofd:Bookmarks>"
		"  <ofd:Annotations>Annotations.xml</ofd:Annotations>"
		"  <ofd:Attachments>Attachments.xml</ofd:Attachments>"
		"  <ofd:CustomTags>CustomTags.xml</ofd:CustomTags>"
		"  <ofd:Extensions>Extensions.xml</ofd:Extensions>"
		"</ofd:Document>"));
	e.push_back(std::make_pair("Doc_0/PublicRes.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Res xmlns:ofd=\"http://www.ofdspec.org/2016\" BaseLoc=\"Res\">"
		"  <ofd:MultiMedias><ofd:MultiMedia ID=\"50\" Type=\"Image\" Format=\"PNG\"><ofd:MediaFile>pic.png</ofd:MediaFile></ofd:MultiMedia></ofd:MultiMedias>"
		"  <ofd:CompositeGraphicUnits><ofd:CompositeGraphicUnit ID=\"60\" Width=\"40\" Height=\"10\">"
		"    <ofd:Content><ofd:Layer ID=\"61\"><ofd:TextObject Boundary=\"0 0 40 5\" Size=\"4\"><ofd:TextCode X=\"0\" Y=\"4\">COMP_STAMP</ofd:TextCode></ofd:TextObject></ofd:Layer></ofd:Content>"
		"  </ofd:CompositeGraphicUnit></ofd:CompositeGraphicUnits>"
		"</ofd:Res>"));
	e.push_back(std::make_pair("Doc_0/Res/pic.png", "\x89PNG\r\n\x1a\nMOCKPNGDATA"));
	e.push_back(std::make_pair("Doc_0/Temps/Temp_0/Content.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
		"  <ofd:Content><ofd:Layer ID=\"91\"><ofd:TextObject Boundary=\"20 5 50 5\" Size=\"4\"><ofd:TextCode X=\"0\" Y=\"4\">TPL_HEADER</ofd:TextCode></ofd:TextObject></ofd:Layer></ofd:Content>"
		"</ofd:Page>"));
	// Deliberately place bottom text before top text in XML order, plus CTM scaling + DeltaX="g 3 4" + multi-line DeltaY
	e.push_back(std::make_pair("Doc_0/Pages/Page_0/Content.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
		"  <ofd:Template TemplateID=\"90\"/>"
		"  <ofd:Content><ofd:Layer ID=\"2\">"
		"    <ofd:TextObject Boundary=\"20 120 100 6\" Size=\"5\"><ofd:TextCode X=\"0\" Y=\"4\">THIRD_BOTTOM</ofd:TextCode></ofd:TextObject>"
		"    <ofd:CompositeObject ResourceID=\"60\" Boundary=\"20 80 40 10\"/>"
		"    <ofd:ImageObject ResourceID=\"50\" Boundary=\"20 95 30 15\"/>"
		"    <ofd:TextObject Boundary=\"20 30 120 6\" CTM=\"0.3528 0 0 0.3528 0 0\" Size=\"12\">"
		"      <ofd:TextCode X=\"0\" Y=\"10\" DeltaX=\"g 3 12\">FIRST_TOP</ofd:TextCode>"
		"    </ofd:TextObject>"
		"    <ofd:TextObject Boundary=\"20 50 80 12\" Size=\"4\">"
		"      <ofd:TextCode X=\"0\" Y=\"4\" DeltaY=\"0 0 0 6 0 0\">ROW1ROW2</ofd:TextCode>"
		"    </ofd:TextObject>"
		"  </ofd:Layer></ofd:Content>"
		"</ofd:Page>"));
	e.push_back(std::make_pair("Doc_0/Annotations.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Annotations xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Page PageID=\"1\"><ofd:FileLoc>Annot_0.xml</ofd:FileLoc></ofd:Page></ofd:Annotations>"));
	e.push_back(std::make_pair("Doc_0/Annot_0.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:PageAnnot xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Annot ID=\"70\" Creator=\"Reviewer\" LastModDate=\"2025-05-01\">"
		"  <ofd:Remark>OFD_ANNOT_REMARK</ofd:Remark>"
		"</ofd:Annot></ofd:PageAnnot>"));
	e.push_back(std::make_pair("Doc_0/Attachments.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Attachments xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Attachment ID=\"80\" Name=\"note.txt\"><ofd:FileLoc>Res/note.txt</ofd:FileLoc></ofd:Attachment></ofd:Attachments>"));
	e.push_back(std::make_pair("Doc_0/Res/note.txt", "OFD_EMBEDDED_TXT_PAYLOAD"));
	e.push_back(std::make_pair("Doc_0/CustomTags.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:CustomTags xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:CustomTag TypeID=\"1\"><ofd:FileLoc>CustomTag0.xml</ofd:FileLoc></ofd:CustomTag></ofd:CustomTags>"));
	e.push_back(std::make_pair("Doc_0/CustomTag0.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?><DocTag>OFD_CUSTOM_TAG_VAL</DocTag>"));
	e.push_back(std::make_pair("Doc_0/Extensions.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?><ofd:Extensions xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Extension AppName=\"Test\"><ofd:ExtendData>OFD_EXTENSION_VAL</ofd:ExtendData></ofd:Extension></ofd:Extensions>"));
	return build_zip_from_entries(e);
}

static std::string build_uof3_spreadsheet()
{
	std::vector<std::pair<std::string, std::string> > e;
	e.push_back(std::make_pair("uof.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\" mimetype_0001=\"vnd.uof.spreadsheet\" version_0003=\"3.0\">"
		"  <uof:概览_0006><uof:工作表统计_0007><uof:工作表摘要_0010 标识符_0008=\"S1\" 名称_0009=\"SheetAlpha\"/></uof:工作表统计_0007></uof:概览_0006>"
		"</uof:UOF_0000>"));
	e.push_back(std::make_pair("_meta/meta.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<元:元数据_5200 xmlns:元=\"http://www.nits.org.cn/uof3/zh-cn/2021/metadata\">"
		"  <元:作者_5204>UOF3Author</元:作者_5204>"
		"  <元:创建日期_5207>2024-12-01T10:00:00</元:创建日期_5207>"
		"</元:元数据_5200>"));
	e.push_back(std::make_pair("sharedStrings.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<表:共享文本集_2504 xmlns:表=\"http://www.nits.org.cn/uof3/zh-cn/2021/spreadsheet\" xmlns:字=\"http://www.nits.org.cn/uof3/zh-cn/2021/wordproc\" 数量_250A=\"2\">"
		"  <表:共享文本_2505><字:句_419D><字:文本串_415B>SS_ALPHA</字:文本串></字:句_419D></表:共享文本_2505>"
		"  <表:共享文本_2505><字:句_419D><字:文本串_415B>SS_BETA</字:文本串></字:句_419D></表:共享文本_2505>"
		"</表:共享文本集_2504>"));
	e.push_back(std::make_pair("content.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<表:电子表格文档_E826 xmlns:表=\"http://www.nits.org.cn/uof3/zh-cn/2021/spreadsheet\"/>"));
	e.push_back(std::make_pair("worksheets/sheet1/content.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<表:工作表_E825 xmlns:表=\"http://www.nits.org.cn/uof3/zh-cn/2021/spreadsheet\" 标识符_E7AC=\"S1\">"
		"  <表:工作表内容_E80E>"
		"    <表:行_E7F1 行号_E7F3=\"1\">"
		"      <表:单元格_E7F2 lh=\"1\" lx=\"shared-text\"><表:值_E817>0</表:值_E817></表:单元格_E7F2>"
		"      <表:单元格_E7F2 lh=\"3\" lx=\"shared-text\"><表:值_E817>1</表:值_E817></表:单元格_E7F2>"
		"      <表:单元格_E7F2 lh=\"4\" lx=\"number\"><表:值_E817>42</表:值_E817></表:单元格_E7F2>"
		"    </表:行_E7F1>"
		"  </表:工作表内容_E80E>"
		"</表:工作表_E825>"));
	e.push_back(std::make_pair("comments.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<批注:批注集_B669 xmlns:批注=\"http://www.nits.org.cn/uof3/zh-cn/2021/comments\">"
		"  <批注:电子表格批注_2103><批注:批注_2104 作者_2108=\"Bob\" 日期_2109=\"2025-01-02\">"
		"    <批注:文本_2106><批注:文本内容_2105>UOF3_CELL_COMMENT</批注:文本内容_2105></批注:文本_2106>"
		"  </批注:批注_2104></批注:电子表格批注_2103>"
		"</批注:批注集_B669>"));
	e.push_back(std::make_pair("hyperlinks.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<超链:链接集_AA0B xmlns:超链=\"http://www.nits.org.cn/uof3/zh-cn/2021/hyperlinks\">"
		"  <超链:超级链接_AA0C 标识符_AA08=\"L1\"><超链:目标_AA01>https://example.org/uof3</超链:目标_AA01><超链:提示_AA05>UOF3Link</超链:提示_AA05></超链:超级链接_AA0C>"
		"</超链:链接集_AA0B>"));
	return build_zip_from_entries(e);
}

static std::string build_encrypted_uof3()
{
	std::vector<std::pair<std::string, std::string> > e;
	e.push_back(std::make_pair("uof.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\"/>"));
	e.push_back(std::make_pair("security/encryption.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<安全:安全_F800 xmlns:安全=\"http://www.nits.org.cn/uof3/zh-cn/2021/security\"><安全:加密_F80A/></安全:安全_F800>"));
	e.push_back(std::make_pair("security/encryptedData.bin", "CIPHERTEXT"));
	return build_zip_from_entries(e);
}

static std::string build_simple_ofd(const char* password_or_null)
{
	std::vector<std::pair<std::string, std::string> > e;
	e.push_back(std::make_pair("OFD.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" Version=\"1.1\" DocType=\"OFD\">"
		"<ofd:DocBody><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>"));
	e.push_back(std::make_pair("Doc_0/Document.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Document xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Pages>"
		"<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
		"</ofd:Pages></ofd:Document>"));
	e.push_back(std::make_pair("Doc_0/Pages/Page_0/Content.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Content><ofd:Layer ID=\"1\">"
		"<ofd:TextObject Boundary=\"10 10 80 6\" Size=\"5\"><ofd:TextCode X=\"0\" Y=\"4\">ZIP_SECRET_OFD_OK</ofd:TextCode></ofd:TextObject>"
		"</ofd:Layer></ofd:Content></ofd:Page>"));
	return build_zip_from_entries(e, password_or_null);
}

static std::string to_utf16le_bom(const std::string& ascii_utf8)
{
	std::string out;
	out.push_back(static_cast<char>(0xFF));
	out.push_back(static_cast<char>(0xFE));
	for (size_t i = 0; i < ascii_utf8.size(); ++i)
	{
		out.push_back(ascii_utf8[i]);
		out.push_back('\0');
	}
	return out;
}

static std::string build_rich_xps(const char* password_or_null = NULL)
{
	std::vector<std::pair<std::string, std::string> > e;
	e.push_back(std::make_pair("[Content_Types].xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
		"<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
		"<Default Extension=\"fdseq\" ContentType=\"application/vnd.ms-package.xps-fixeddocumentsequence+xml\"/>"
		"<Default Extension=\"fdoc\" ContentType=\"application/vnd.ms-package.xps-fixeddocument+xml\"/>"
		"<Default Extension=\"fpage\" ContentType=\"application/vnd.ms-package.xps-fixedpage+xml\"/>"
		"<Default Extension=\"png\" ContentType=\"image/png\"/>"
		"</Types>"));
	e.push_back(std::make_pair("_rels/.rels",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
		"<Relationship Id=\"r1\" Type=\"http://schemas.microsoft.com/xps/2005/06/fixedrepresentation\" Target=\"/FixedDocSeq.fdseq\"/>"
		"<Relationship Id=\"r2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"/docProps/core.xml\"/>"
		"<Relationship Id=\"r3\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/thumbnail\" Target=\"/docProps/thumbnail.png\"/>"
		"</Relationships>"));
	e.push_back(std::make_pair("docProps/core.xml",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" "
		"xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\">"
		"<dc:title>XpsTitle</dc:title><dc:creator>XpsAuthor</dc:creator>"
		"<dcterms:created>2025-05-06T08:09:10Z</dcterms:created>"
		"</cp:coreProperties>"));
	e.push_back(std::make_pair("docProps/thumbnail.png", std::string("\x89PNG\r\n\x1a\nTHUMB", 13)));
	e.push_back(std::make_pair("Resources/scan page.png", std::string("\x89PNG\r\n\x1a\nXPSIMG", 14)));
	e.push_back(std::make_pair("FixedDocSeq.fdseq", to_utf16le_bom(
		"<FixedDocumentSequence xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
		"<DocumentReference Source=\"/Documents/1/FixedDoc.fdoc\"/>"
		"<DocumentReference Source=\"/Documents/2/FixedDoc.fdoc\"/>"
		"</FixedDocumentSequence>")));
	e.push_back(std::make_pair("Documents/1/FixedDoc.fdoc", to_utf16le_bom(
		"<FixedDocument xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
		"<PageContent Source=\"Pages/1.fpage\"/>"
		"</FixedDocument>")));
	e.push_back(std::make_pair("Documents/2/FixedDoc.fdoc", to_utf16le_bom(
		"<FixedDocument xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
		"<PageContent Source=\"Pages/1.fpage\"/>"
		"</FixedDocument>")));
	e.push_back(std::make_pair("Documents/1/Pages/1.fpage", to_utf16le_bom(
		"<FixedPage xmlns=\"http://schemas.microsoft.com/xps/2005/06\" "
		"xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" "
		"xmlns:x3d=\"http://schemas.openxps.org/oxps/v1.0/x3d\" Width=\"816\" Height=\"1056\">"
		"  <Glyphs OriginX=\"40\" OriginY=\"300\" FontRenderingEmSize=\"12\" UnicodeString=\"XPS_BOTTOM\"/>"
		"  <Canvas RenderTransform=\"1,0,0,1,0,80\">"
		"    <Glyphs OriginX=\"220\" OriginY=\"40\" FontRenderingEmSize=\"12\" UnicodeString=\"XPS_RIGHT\"/>"
		"    <Glyphs OriginX=\"40\" OriginY=\"40\" FontRenderingEmSize=\"12\" UnicodeString=\"XPS_LEFT\"/>"
		"  </Canvas>"
		"  <Canvas><Canvas.RenderTransform><MatrixTransform Matrix=\"1,0,0,1,0,10\"/></Canvas.RenderTransform>"
		"    <Glyphs OriginX=\"40\" OriginY=\"30\" FontRenderingEmSize=\"14\" FixedPage.NavigateUri=\"https://example.org/xps-link\" UnicodeString=\"{}{XPS_FIRST_ROW}\"/>"
		"  </Canvas>"
		"  <mc:AlternateContent>"
		"    <mc:Choice Requires=\"x3d\"><Glyphs OriginX=\"40\" OriginY=\"250\" UnicodeString=\"UNSUPPORTED_X3D_SKIP\"/></mc:Choice>"
		"    <mc:Fallback><Glyphs OriginX=\"40\" OriginY=\"250\" UnicodeString=\"MCE_FALLBACK_OK\"/></mc:Fallback>"
		"  </mc:AlternateContent>"
		"  <Path Data=\"M 0,0 L 100,0 L 100,100 L 0,100 Z\"><Path.Fill>"
		"    <ImageBrush ImageSource=\"{ColorConvertedBitmap /Resources/scan%20page.png /Resources/srgb.icc}\"/>"
		"  </Path.Fill></Path>"
		"</FixedPage>")));
	e.push_back(std::make_pair("Documents/2/Pages/1.fpage", to_utf16le_bom(
		"<FixedPage xmlns=\"http://schemas.microsoft.com/xps/2005/06\" Width=\"816\" Height=\"1056\">"
		"  <Glyphs OriginX=\"40\" OriginY=\"40\" FontRenderingEmSize=\"12\" UnicodeString=\"XPS_DOC2_PAGE\"/>"
		"</FixedPage>")));
	return build_zip_from_entries(e, password_or_null);
}

static std::string build_openxps_doc()
{
	std::vector<std::pair<std::string, std::string> > e;
	e.push_back(std::make_pair("FixedDocumentSequence.fdseq",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<FixedDocumentSequence xmlns=\"http://schemas.openxps.org/oxps/v1.0\">"
		"<DocumentReference Source=\"/Documents/1/FixedDocument.fdoc\"/>"
		"</FixedDocumentSequence>"));
	e.push_back(std::make_pair("Documents/1/FixedDocument.fdoc",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<FixedDocument xmlns=\"http://schemas.openxps.org/oxps/v1.0\">"
		"<PageContent Source=\"Pages/1.fpage\"/>"
		"</FixedDocument>"));
	e.push_back(std::make_pair("Documents/1/Pages/1.fpage",
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<FixedPage xmlns=\"http://schemas.openxps.org/oxps/v1.0\" Width=\"793\" Height=\"1122\">"
		"<Glyphs OriginX=\"50\" OriginY=\"100\" FontRenderingEmSize=\"14\" UnicodeString=\"OXPS_TEXT_OK\"/>"
		"</FixedPage>"));
	return build_zip_from_entries(e);
}

static std::string encode_base64_raw(const unsigned char* data, size_t len)
{
	static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve(((len + 2) / 3) * 4);
	for (size_t i = 0; i < len; i += 3)
	{
		unsigned int b0 = data[i];
		unsigned int b1 = (i + 1 < len) ? data[i + 1] : 0;
		unsigned int b2 = (i + 2 < len) ? data[i + 2] : 0;
		unsigned int n = (b0 << 16) | (b1 << 8) | b2;
		out.push_back(kB64[(n >> 18) & 0x3F]);
		out.push_back(kB64[(n >> 12) & 0x3F]);
		out.push_back((i + 1 < len) ? kB64[(n >> 6) & 0x3F] : '=');
		out.push_back((i + 2 < len) ? kB64[n & 0x3F] : '=');
	}
	return out;
}

static std::string encode_chunked_base64(const std::string& raw, size_t chunk_size)
{
	std::string out;
	for (size_t off = 0; off < raw.size(); off += chunk_size)
	{
		size_t len = std::min(chunk_size, raw.size() - off);
		out += encode_base64_raw(reinterpret_cast<const unsigned char*>(raw.data() + off), len);
	}
	return out;
}

static std::string build_ole10native_stream(const std::string& filename, const std::string& payload)
{
	std::string body;
	push_u16_le(body, 0x0002);
	body += filename;
	body.push_back('\0');
	body += filename;
	body.push_back('\0');
	push_u16_le(body, 0x0000);
	push_u16_le(body, 0x0003);
	push_u32_le(body, 0);
	push_u32_le(body, static_cast<uint32_t>(payload.size()));
	body += payload;
	std::string full;
	push_u32_le(full, static_cast<uint32_t>(body.size()));
	full += body;
	return full;
}

static std::string build_minimal_ole2_with_ole10native(const std::string& ole10)
{
	const size_t sector_size = 512;
	const size_t data_sectors = (ole10.size() + sector_size - 1) / sector_size;
	const size_t total_sectors = 1 + 1 + 1 + data_sectors; // header + FAT + dir + data
	std::string out(total_sectors * sector_size, '\0');

	// Header (sector -1 at offset 0)
	const unsigned char magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
	std::memcpy(&out[0], magic, 8);
	auto put16 = [&out](size_t off, uint16_t v) {
		out[off] = static_cast<char>(v & 0xFF);
		out[off + 1] = static_cast<char>((v >> 8) & 0xFF);
	};
	auto put32 = [&out](size_t off, uint32_t v) {
		out[off] = static_cast<char>(v & 0xFF);
		out[off + 1] = static_cast<char>((v >> 8) & 0xFF);
		out[off + 2] = static_cast<char>((v >> 16) & 0xFF);
		out[off + 3] = static_cast<char>((v >> 24) & 0xFF);
	};
	put16(24, 0x003E);
	put16(26, 0x0003);
	put16(28, 0xFFFE);
	put16(30, 9);
	put16(32, 6);
	put32(44, 1);          // num FAT sectors
	put32(48, 1);          // first directory sector
	put32(56, 4096);       // mini stream cutoff (ole10 >= 4096 avoids MiniFAT)
	put32(60, 0xFFFFFFFE); // first MiniFAT sector
	put32(64, 0);          // num MiniFAT sectors
	put32(68, 0xFFFFFFFE); // first DIFAT sector
	put32(72, 0);          // num DIFAT sectors
	put32(76, 0);          // DIFAT[0] = FAT sector 0
	for (size_t i = 1; i < 109; ++i)
		put32(76 + i * 4, 0xFFFFFFFF);

	// FAT (sector 0 at offset 512)
	const size_t fat_off = sector_size;
	for (size_t i = 0; i < 128; ++i)
		put32(fat_off + i * 4, 0xFFFFFFFF);
	put32(fat_off + 0 * 4, 0xFFFFFFFD); // FATSECT
	put32(fat_off + 1 * 4, 0xFFFFFFFE); // Dir ENDOFCHAIN
	for (size_t s = 0; s < data_sectors; ++s)
		put32(fat_off + (2 + s) * 4, (s + 1 < data_sectors) ? static_cast<uint32_t>(2 + s + 1) : 0xFFFFFFFE);

	// Directory (sector 1 at offset 1024)
	auto write_dir_entry = [&](size_t idx, const char* ascii_name, uint8_t type, uint32_t child, uint32_t start_sec, uint32_t sz) {
		size_t base = 2 * sector_size + idx * 128;
		size_t nlen = ascii_name ? std::strlen(ascii_name) : 0;
		for (size_t k = 0; k < nlen; ++k)
			put16(base + k * 2, static_cast<unsigned char>(ascii_name[k]));
		put16(base + 64, nlen ? static_cast<uint16_t>((nlen + 1) * 2) : 0);
		out[base + 66] = static_cast<char>(type);
		out[base + 67] = 1; // black node
		put32(base + 68, 0xFFFFFFFF); // left
		put32(base + 72, 0xFFFFFFFF); // right
		put32(base + 76, child);      // child
		put32(base + 116, start_sec);
		put32(base + 120, sz);
	};
	write_dir_entry(0, "Root Entry", 5, 1, 0xFFFFFFFE, 0);
	write_dir_entry(1, "\x01Ole10Native", 2, 0xFFFFFFFF, 2, static_cast<uint32_t>(ole10.size()));
	write_dir_entry(2, NULL, 0, 0xFFFFFFFF, 0, 0);
	write_dir_entry(3, NULL, 0, 0xFFFFFFFF, 0, 0);

	// Stream sectors starting at sector 2 (offset 1536)
	std::memcpy(&out[3 * sector_size], ole10.data(), ole10.size());
	return out;
}

struct UofCapturedImages
{
	std::vector<std::string> names;
	std::vector<std::string> payloads;
	std::string reply;
};

static const char* DOCTOTEXT_CALL test_uof_capture_cb(const char* name, const char* buf, size_t sz, void* user_data)
{
	UofCapturedImages* cap = static_cast<UofCapturedImages*>(user_data);
	cap->names.push_back(name ? name : "");
	cap->payloads.push_back((buf && sz > 0) ? std::string(buf, sz) : std::string());
	cap->reply = std::string("[IMG:") + (name ? name : "") + ":" + std::to_string(sz) + "]";
	return cap->reply.c_str();
}

int main()
{
	int ok = 1;

	// 1. Format sniffing without extensions (via buffer and mismatched .bin/.xml/.zip files)
	std::string ofd_buf = build_rich_ofd();
	std::string uof3_buf = build_uof3_spreadsheet();
	std::string uof3_enc_buf = build_encrypted_uof3();
	std::string uof1_flat =
		"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
		"<uof:UOF xmlns:uof=\"http://schemas.uof.org/cn/2003/uof\" xmlns:字=\"http://schemas.uof.org/cn/2003/uof-wordproc\" uof:version=\"1.1\">"
		"  <uof:元数据><uof:作者>UOF1Author</uof:作者></uof:元数据>"
		"  <uof:文字处理><uof:主体>"
		"    <字:分节><字:节属性><字:奇数页页眉><字:段落><字:句><字:文本串>UOF1_HDR</字:文本串></字:句></字:段落></字:奇数页页眉></字:节属性></字:分节>"
		"    <字:段落><字:句><字:文本串>UOF1_BODY</字:文本串><字:脚注><字:段落><字:句><字:文本串>UOF1_FOOTNOTE</字:文本串></字:句></字:段落></字:脚注></字:句></字:段落>"
		"  </uof:主体></uof:文字处理>"
		"</uof:UOF>";

	const std::string p_ofd = "/tmp/test_probe_ofd.bin";
	const std::string p_uof3 = "/tmp/test_probe_uof3.bin";
	const std::string p_uof1 = "/tmp/test_probe_uof1.xml";
	const std::string p_uof3_enc = "/tmp/test_probe_uof3_enc.bin";
	const std::string p_ofd_enc = "/tmp/test_enc_secret.ofd";
	const std::string p_ofd_empty = "/tmp/test_enc_empty.ofd";

	ok &= assert_true(write_temp_file(p_ofd, ofd_buf), "write temp ofd");
	ok &= assert_true(write_temp_file(p_uof3, uof3_buf), "write temp uof3");
	ok &= assert_true(write_temp_file(p_uof1, uof1_flat), "write temp uof1");
	ok &= assert_true(write_temp_file(p_uof3_enc, uof3_enc_buf), "write temp uof3_enc");
	ok &= assert_true(write_temp_file(p_ofd_enc, build_simple_ofd("secret123")), "write temp ofd_enc");
	ok &= assert_true(write_temp_file(p_ofd_empty, build_simple_ofd("")), "write temp ofd_empty");

	doctotext_parser_type pt = DOCTOTEXT_PARSER_AUTO;
	int is_enc = 0;

	ok &= assert_true(doctotext_probe_file(p_ofd.c_str(), &pt, &is_enc) == 1 && pt == DOCTOTEXT_PARSER_OFD && is_enc == 0,
	                  "probe OFD renamed .bin");
	ok &= assert_true(doctotext_probe_file(p_uof3.c_str(), &pt, &is_enc) == 1 && pt == DOCTOTEXT_PARSER_UOF && is_enc == 0,
	                  "probe UOF3 renamed .zip");
	ok &= assert_true(doctotext_probe_file(p_uof1.c_str(), &pt, &is_enc) == 1 && pt == DOCTOTEXT_PARSER_UOF && is_enc == 0,
	                  "probe UOF1 flat XML renamed .xml");
	ok &= assert_true(doctotext_probe_file(p_uof3_enc.c_str(), &pt, &is_enc) == 1 && pt == DOCTOTEXT_PARSER_UOF && is_enc == 1,
	                  "probe encrypted UOF3");
	ok &= assert_true(doctotext_probe_file(p_ofd_enc.c_str(), &pt, &is_enc) == 1 && pt == DOCTOTEXT_PARSER_OFD && is_enc == 1,
	                  "probe PKZIP-encrypted OFD");
	ok &= assert_true(doctotext_probe_file(p_ofd_empty.c_str(), &pt, &is_enc) == 1 && pt == DOCTOTEXT_PARSER_OFD && is_enc == 0,
	                  "probe empty-password PKZIP OFD reports unencrypted after weak-pw unlock");
	ok &= assert_true(std::strcmp(doctotext_parser_type_name(DOCTOTEXT_PARSER_OFD), "OFD") == 0, "OFD parser name");
	ok &= assert_true(std::strcmp(doctotext_parser_type_name(DOCTOTEXT_PARSER_UOF), "UOF") == 0, "UOF parser name");

	// Buffer sniffing
	ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(ofd_buf.data(), ofd_buf.size(), &pt) == 1 && pt == DOCTOTEXT_PARSER_OFD,
	                  "buffer sniff OFD");
	ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(uof3_buf.data(), uof3_buf.size(), &pt) == 1 && pt == DOCTOTEXT_PARSER_UOF,
	                  "buffer sniff UOF3");
	ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(uof1_flat.data(), uof1_flat.size(), &pt) == 1 && pt == DOCTOTEXT_PARSER_UOF,
	                  "buffer sniff UOF1");

	// 2. Rich OFD extraction + layout order + image callback + metadata
	{
		int img_calls = 0;
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_extractor_params_set_parse_embedded_files(params, 1);
		doctotext_extractor_params_set_parse_document_images(params, 1);
		doctotext_extractor_params_set_image_parser_callback(params, &test_image_cb, &img_calls);
		DocToTextException* exc = NULL;
		doctotext_status st = DOCTOTEXT_STATUS_OK;
		DocToTextExtractedData* data = doctotext_process_file_ex(p_ofd.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && data != NULL && exc == NULL, "rich OFD status OK");
		std::string txt = data ? doctotext_extracted_data_get_text(data) : "";
		ok &= assert_true(img_calls == 1, "OFD ImageObject callback invoked");
		size_t pos_tpl = txt.find("TPL_HEADER");
		size_t pos_top = txt.find("FIRST_TOP");
		size_t pos_r1 = txt.find("ROW1");
		size_t pos_r2 = txt.find("ROW2");
		size_t pos_comp = txt.find("COMP_STAMP");
		size_t pos_bot = txt.find("THIRD_BOTTOM");
		ok &= assert_true(pos_tpl != std::string::npos && pos_top != std::string::npos &&
		                  pos_comp != std::string::npos && pos_bot != std::string::npos,
		                  "rich OFD expected tokens present");
		ok &= assert_true(pos_tpl < pos_top && pos_top < pos_r1 && pos_r1 < pos_r2 && pos_r2 < pos_comp && pos_comp < pos_bot,
		                  "rich OFD layout reading order (Y-sorted)");
		ok &= assert_true(txt.find("[IMG:Doc_0/Res/pic.png:") != std::string::npos, "OFD embedded OCR injected");
		ok &= assert_true(txt.find("OFD_ANNOT_REMARK") != std::string::npos, "OFD annotation remark");
		ok &= assert_true(txt.find("OutlineChapter1") != std::string::npos, "OFD outline");
		ok &= assert_true(txt.find("UserBookmarkA") != std::string::npos, "OFD bookmark");
		ok &= assert_true(txt.find("OFD_CUSTOM_TAG_VAL") != std::string::npos, "OFD CustomTag");
		ok &= assert_true(txt.find("OFD_EXTENSION_VAL") != std::string::npos, "OFD Extension");
		ok &= assert_true(txt.find("OFD_EMBEDDED_TXT_PAYLOAD") != std::string::npos, "OFD embedded attachment");
		if (data) doctotext_free_extracted_data(data);
		if (exc) doctotext_free_exception(exc);
		doctotext_free_extractor_params(params);

		PlainTextExtractor ext;
		Metadata meta;
		ok &= assert_true(ext.extractMetadata(p_ofd, meta), "OFD extractMetadata");
		ok &= assert_true(std::string(meta.author()) == "TesterLi", "OFD author");
		ok &= assert_true(meta.creationDate().tm_year == 125 && meta.creationDate().tm_mon == 3 && meta.creationDate().tm_mday == 9,
		                  "OFD single-digit CreationDate parsed");
		ok &= assert_true(meta.pageCount() == 1, "OFD pageCount");
		ok &= assert_true(meta.hasField("Dept") && std::string(meta.getField("Dept").getString()) == "Security", "OFD CustomData");
	}

	// 3. UOF 3.0 sharedStrings + multi-sheet + comments + hyperlinks + metadata
	{
		PlainTextExtractor ext;
		FormattingStyle fs;
		fs.url_style = URL_STYLE_EXTENDED;
		ext.setFormattingStyle(fs);
		std::string txt;
		ok &= assert_true(ext.processFile(p_uof3, txt), "UOF3 processFile");
		ok &= assert_true(txt.find("SheetAlpha") != std::string::npos, "UOF3 sheet name");
		ok &= assert_true(txt.find("SS_ALPHA") != std::string::npos && txt.find("SS_BETA") != std::string::npos && txt.find("42") != std::string::npos,
		                  "UOF3 sharedStrings & numeric cell");
		ok &= assert_true(txt.find("UOF3_CELL_COMMENT") != std::string::npos, "UOF3 comment");
		ok &= assert_true(txt.find("https://example.org/uof3") != std::string::npos, "UOF3 hyperlink");
		std::vector<Link> uof_links;
		ext.getParsedLinks(uof_links);
		ok &= assert_true(uof_links.size() == 1 && std::string(uof_links[0].getLinkUrl()) == "https://example.org/uof3", "UOF3 getParsedLinks");

		Metadata meta;
		ok &= assert_true(ext.extractMetadata(p_uof3, meta), "UOF3 extractMetadata");
		ok &= assert_true(std::string(meta.author()) == "UOF3Author", "UOF3 author");
	}

	// 4. UOF 1.1 headers/footers + footnotes
	{
		PlainTextExtractor ext;
		std::string txt;
		ok &= assert_true(ext.processFile(p_uof1, txt), "UOF1 processFile");
		ok &= assert_true(txt.find("UOF1_HDR") != std::string::npos &&
		                  txt.find("UOF1_BODY") != std::string::npos &&
		                  txt.find("UOF1_FOOTNOTE") != std::string::npos,
		                  "UOF1 header + body + footnote");
	}

	// 5. Encrypted OFD & UOF (no password -> ENCRYPTED; wrong -> ENCRYPTED; right / callback / weak empty -> OK)
	{
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		DocToTextException* exc = NULL;
		doctotext_status st = DOCTOTEXT_STATUS_OK;

		DocToTextExtractedData* d1 = doctotext_process_file_ex(p_ofd_enc.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_ENCRYPTED && d1 == NULL, "PKZIP OFD without password -> ENCRYPTED");
		if (d1) doctotext_free_extracted_data(d1);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		doctotext_extractor_params_set_password(params, "badpass");
		DocToTextExtractedData* d2 = doctotext_process_file_ex(p_ofd_enc.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_ENCRYPTED && d2 == NULL, "PKZIP OFD with wrong password -> ENCRYPTED");
		if (d2) doctotext_free_extracted_data(d2);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		doctotext_extractor_params_set_password(params, "secret123");
		DocToTextExtractedData* d3 = doctotext_process_file_ex(p_ofd_enc.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d3 != NULL &&
		                  std::strstr(doctotext_extracted_data_get_text(d3), "ZIP_SECRET_OFD_OK") != NULL,
		                  "PKZIP OFD explicit password decrypt");
		if (d3) doctotext_free_extracted_data(d3);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		doctotext_extractor_params_set_password(params, NULL);
		doctotext_extractor_params_set_password_callback(params, &test_pw_cb, NULL);
		DocToTextExtractedData* d4 = doctotext_process_file_ex(p_ofd_enc.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d4 != NULL &&
		                  std::strstr(doctotext_extracted_data_get_text(d4), "ZIP_SECRET_OFD_OK") != NULL,
		                  "PKZIP OFD password callback decrypt");
		if (d4) doctotext_free_extracted_data(d4);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }
		doctotext_free_extractor_params(params);

		DocToTextExtractorParams* p_plain = doctotext_create_extractor_params();
		DocToTextExtractedData* d5 = doctotext_process_file_ex(p_ofd_empty.c_str(), p_plain, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d5 != NULL &&
		                  std::strstr(doctotext_extracted_data_get_text(d5), "ZIP_SECRET_OFD_OK") != NULL,
		                  "PKZIP OFD empty weak password auto-unlock");
		if (d5) doctotext_free_extracted_data(d5);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		DocToTextExtractedData* d6 = doctotext_process_file_ex(p_uof3_enc.c_str(), p_plain, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_ENCRYPTED && d6 == NULL, "UOF3 /security/encryptedData.bin -> ENCRYPTED");
		if (d6) doctotext_free_extracted_data(d6);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }
		doctotext_free_extractor_params(p_plain);
	}

	// 6. OFD nested Boundary + CTM composition & >8MB image limit
	std::string p_ofd_ctm = "/tmp/test_probe_ofd_ctm.bin";
	{
		std::string huge_comp;
		uint32_t huge_crc = 0;
		const size_t huge_len = static_cast<size_t>(8) * 1024u * 1024u + 1u;
		ok &= assert_true(deflate_repeated_byte('A', huge_len, huge_comp, huge_crc), "deflate 8MB+1 image");
		std::vector<ZipBuildEntry> ents(6);
		ents[0] = ZipBuildEntry{"OFD.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\">"
			"  <ofd:DocBody><ofd:DocInfo/><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody>"
			"</ofd:OFD>", 0, 0, 0, false};
		ents[1] = ZipBuildEntry{"Doc_0/Document.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<ofd:Document xmlns:ofd=\"http://www.ofdspec.org/2016\">"
			"  <ofd:CommonData><ofd:DocumentRes>DocRes.xml</ofd:DocumentRes></ofd:CommonData>"
			"  <ofd:Pages><ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/></ofd:Pages>"
			"</ofd:Document>", 0, 0, 0, false};
		ents[2] = ZipBuildEntry{"Doc_0/DocRes.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<ofd:Res xmlns:ofd=\"http://www.ofdspec.org/2016\" BaseLoc=\"Res\">"
			"  <ofd:MultiMedias>"
			"    <ofd:MultiMedia ID=\"10\" Type=\"Image\"><ofd:MediaFile>small.png</ofd:MediaFile></ofd:MultiMedia>"
			"    <ofd:MultiMedia ID=\"11\" Type=\"Image\"><ofd:MediaFile>huge.png</ofd:MediaFile></ofd:MultiMedia>"
			"  </ofd:MultiMedias>"
			"</ofd:Res>", 0, 0, 0, false};
		ents[3] = ZipBuildEntry{"Doc_0/Res/small.png", std::string("PNG_16_BYTES_IMG"), 0, 0, 0, false};
		ents[4] = ZipBuildEntry{"Doc_0/Res/huge.png", huge_comp, static_cast<uint32_t>(huge_len), huge_crc, 8, true};
		// PageBlock Boundary=(10,20) + CTM=(2,0,0,2,0,0): TextObject Boundary=(5,5), TextCode Y=4 -> (20, 38)
		// Direct Layer TextObject Boundary=(10,34), TextCode Y=4 -> (10, 38)
		ents[5] = ZipBuildEntry{"Doc_0/Pages/Page_0/Content.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\">"
			"  <ofd:Content><ofd:Layer ID=\"1\">"
			"    <ofd:PageBlock ID=\"2\" Boundary=\"10 20 80 30\" CTM=\"2 0 0 2 0 0\">"
			"      <ofd:TextObject ID=\"3\" Boundary=\"5 5 30 5\" Size=\"3\">"
			"        <ofd:TextCode X=\"0\" Y=\"4\">NESTED_CTM_RIGHT</ofd:TextCode>"
			"      </ofd:TextObject>"
			"    </ofd:PageBlock>"
			"    <ofd:TextObject ID=\"4\" Boundary=\"10 34 8 5\" Size=\"4\">"
			"      <ofd:TextCode X=\"0\" Y=\"4\">NESTED_CTM_LEFT</ofd:TextCode>"
			"    </ofd:TextObject>"
			"    <ofd:ImageObject ID=\"5\" Boundary=\"10 60 20 20\" ResourceID=\"10\"/>"
			"    <ofd:ImageObject ID=\"6\" Boundary=\"10 90 20 20\" ResourceID=\"11\"/>"
			"  </ofd:Layer></ofd:Content>"
			"</ofd:Page>", 0, 0, 0, false};
		ok &= assert_true(write_temp_file(p_ofd_ctm, build_zip_custom(ents)), "write OFD CTM/8MB test file");

		int img_calls = 0;
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_extractor_params_set_parse_document_images(params, 1);
		doctotext_extractor_params_set_image_parser_callback(params, &test_image_cb, &img_calls);
		DocToTextException* exc = NULL;
		doctotext_status st = DOCTOTEXT_STATUS_OK;
		DocToTextExtractedData* data = doctotext_process_file_ex(p_ofd_ctm.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && data != NULL && exc == NULL, "OFD CTM/8MB status OK");
		std::string txt = data ? doctotext_extracted_data_get_text(data) : "";
		if (data) doctotext_free_extracted_data(data);
		if (exc) doctotext_free_exception(exc);
		doctotext_free_extractor_params(params);
		size_t p_left = txt.find("NESTED_CTM_LEFT");
		size_t p_right = txt.find("NESTED_CTM_RIGHT");
		ok &= assert_true(p_left != std::string::npos && p_right != std::string::npos && p_left < p_right,
		                  "OFD nested CTM*Boundary reading order");
		ok &= assert_true(img_calls == 1 &&
		                  txt.find("[IMG:Doc_0/Res/small.png:16]") != std::string::npos &&
		                  txt.find("huge.png") == std::string::npos,
		                  "OFD skips >8MB image while keeping <=8MB image");
	}

	// 7. UOF 3.0 out-of-range column (>16384) cleanly skipped without colliding into next_col
	std::string p_uof3_oob = "/tmp/test_probe_uof3_oob.bin";
	{
		std::vector<std::pair<std::string, std::string> > uof_oob;
		uof_oob.push_back(std::make_pair(std::string("uof.xml"),
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\" mimetype_0001=\"vnd.uof.spreadsheet\" version_0003=\"3.0\">"
			"  <uof:概览_0006><uof:工作表统计_0007><uof:工作表摘要_0010 标识符_0008=\"S1\" 名称_0009=\"OOBSheet\"/></uof:工作表统计_0007></uof:概览_0006>"
			"</uof:UOF_0000>"));
		uof_oob.push_back(std::make_pair(std::string("content.xml"),
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<表:电子表格文档_E826 xmlns:表=\"http://www.nits.org.cn/uof3/zh-cn/2021/spreadsheet\"/>"));
		uof_oob.push_back(std::make_pair(std::string("worksheets/sheet1/content.xml"),
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<表:工作表_E825 xmlns:表=\"http://www.nits.org.cn/uof3/zh-cn/2021/spreadsheet\" 标识符_E7AC=\"S1\">"
			"  <表:工作表内容_E80E><表:行_E7F1 行号_E7F3=\"1\">"
			"    <表:单元格_E7F2 列号=\"1\"><表:值_E817>VALID_COL_1</表:值_E817></表:单元格_E7F2>"
			"    <表:单元格_E7F2 列号=\"20000\"><表:值_E817>OOB_COL_20000</表:值_E817></表:单元格_E7F2>"
			"    <表:单元格_E7F2 列号=\"2\"><表:值_E817>VALID_COL_2</表:值_E817></表:单元格_E7F2>"
			"  </表:行_E7F1></表:工作表内容_E80E>"
			"</表:工作表_E825>"));
		ok &= assert_true(write_temp_file(p_uof3_oob, build_zip_from_entries(uof_oob)), "write UOF3 OOB col file");
		PlainTextExtractor ext;
		std::string txt;
		ok &= assert_true(ext.processFile(p_uof3_oob, txt), "UOF3 OOB col processFile");
		ok &= assert_true(txt.find("VALID_COL_1") != std::string::npos &&
		                  txt.find("VALID_COL_2") != std::string::npos &&
		                  txt.find("OOB_COL_20000") == std::string::npos,
		                  "UOF3 skips 列号 > 16384 safely");
	}

	// 8. Encrypted ZIP entry >128MB cap rejection even with valid password
	std::string p_zip_bomb = "/tmp/test_probe_zip_128m.bin";
	{
		std::string bomb_comp;
		uint32_t bomb_crc = 0;
		const size_t bomb_len = static_cast<size_t>(129) * 1024u * 1024u;
		ok &= assert_true(deflate_repeated_byte('Z', bomb_len, bomb_comp, bomb_crc), "deflate 129MB bomb");
		std::vector<ZipBuildEntry> ents(2);
		ents[0] = ZipBuildEntry{"OFD.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\">"
			"  <ofd:DocBody><ofd:DocInfo/><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody>"
			"</ofd:OFD>", 0, 0, 0, false};
		ents[1] = ZipBuildEntry{"Doc_0/Document.xml", bomb_comp, static_cast<uint32_t>(bomb_len), bomb_crc, 8, true};
		ok &= assert_true(write_temp_file(p_zip_bomb, build_zip_custom(ents, "secret123")), "write 129MB encrypted ZIP");

		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_extractor_params_set_password(params, "secret123");
		DocToTextException* exc = NULL;
		doctotext_status st = DOCTOTEXT_STATUS_OK;
		DocToTextExtractedData* d = doctotext_process_file_ex(p_zip_bomb.c_str(), params, &st, &exc);
		ok &= assert_true(d == NULL && st != DOCTOTEXT_STATUS_OK, "129MB encrypted ZIP rejected safely");
		if (d) doctotext_free_extracted_data(d);
		if (exc) doctotext_free_exception(exc);
		doctotext_free_extractor_params(params);
	}

	// 9. gmssl_lite official GB/T 32905 (SM3), GB/T 32907 (SM4), SM4-CBC-PKCS7 & PBKDF2-HMAC-SM3
	{
		// SM3("abc") == 66c7f0f462eeedd9d1f2d46bdc10e4e24167c4875cf2f7a2297da02b8f4ba8e0
		const uint8_t expected_sm3[32] = {
			0x66,0xc7,0xf0,0xf4,0x62,0xee,0xed,0xd9,0xd1,0xf2,0xd4,0x6b,0xdc,0x10,0xe4,0xe2,
			0x41,0x67,0xc4,0x87,0x5c,0xf2,0xf7,0xa2,0x29,0x7d,0xa0,0x2b,0x8f,0x4b,0xa8,0xe0
		};
		SM3_CTX sm3;
		uint8_t digest[32];
		sm3_init(&sm3);
		sm3_update(&sm3, reinterpret_cast<const uint8_t*>("abc"), 3);
		sm3_finish(&sm3, digest);
		ok &= assert_true(std::memcmp(digest, expected_sm3, 32) == 0, "gmssl_lite SM3 GB/T 32905 vector");

		// SM4 ECB("0123456789abcdeffedcba9876543210", key="0123456789abcdeffedcba9876543210")
		// == 681edf34d206965e86b3e94f536e4246
		const uint8_t sm4_kv[16] = {
			0x01,0x23,0x45,0x67,0x89,0xab,0xcd,0xef,0xfe,0xdc,0xba,0x98,0x76,0x54,0x32,0x10
		};
		const uint8_t expected_sm4[16] = {
			0x68,0x1e,0xdf,0x34,0xd2,0x06,0x96,0x5e,0x86,0xb3,0xe9,0x4f,0x53,0x6e,0x42,0x46
		};
		SM4_KEY enc_k, dec_k;
		uint8_t cblk[16], pblk[16];
		sm4_set_encrypt_key(&enc_k, sm4_kv);
		sm4_encrypt(&enc_k, sm4_kv, cblk);
		ok &= assert_true(std::memcmp(cblk, expected_sm4, 16) == 0, "gmssl_lite SM4 GB/T 32907 encrypt vector");
		sm4_set_decrypt_key(&dec_k, sm4_kv);
		sm4_encrypt(&dec_k, cblk, pblk);
		ok &= assert_true(std::memcmp(pblk, sm4_kv, 16) == 0, "gmssl_lite SM4 GB/T 32907 decrypt roundtrip");

		// SM4-CBC-PKCS7 + PBKDF2-HMAC-SM3 roundtrip
		const uint8_t salt[8] = {0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88};
		uint8_t derived[32];
		ok &= assert_true(sm3_pbkdf2("123456", 6, salt, sizeof(salt), 10000, sizeof(derived), derived) == 1,
		                  "gmssl_lite sm3_pbkdf2");
		const std::string plain_msg = "DocToText SM4-CBC test payload!";
		uint8_t ct[64], pt_out[64];
		size_t ct_len = 0, pt_len = 0;
		SM4_KEY k_enc, k_dec;
		sm4_set_encrypt_key(&k_enc, derived);
		sm4_set_decrypt_key(&k_dec, derived);
		ok &= assert_true(sm4_cbc_padding_encrypt(&k_enc, derived + 16,
		                                          reinterpret_cast<const uint8_t*>(plain_msg.data()),
		                                          plain_msg.size(), ct, &ct_len) == 1,
		                  "gmssl_lite sm4_cbc_padding_encrypt");
		ok &= assert_true(sm4_cbc_padding_decrypt(&k_dec, derived + 16, ct, ct_len, pt_out, &pt_len) == 1 &&
		                  pt_len == plain_msg.size() &&
		                  std::memcmp(pt_out, plain_msg.data(), plain_msg.size()) == 0,
		                  "gmssl_lite sm4_cbc_padding_decrypt roundtrip");
	}

	// 10. Yozo UOF 3.0 SM3/SM4 encryption & decryption end-to-end (explicit password, callback, metadata)
	std::string p_uof3_yozo = "/tmp/test_probe_uof3_yozo.bin";
	std::string p_uof3_zip_enc = "/tmp/test_probe_uof3_zip_enc.bin";
	std::string p_uof3_yozo_corrupt = "/tmp/test_probe_uof3_yozo_corrupt.bin";
	std::string p_uof3_yozo_utf8 = "/tmp/test_probe_uof3_yozo_utf8.bin";
	{
		static const uint8_t SBOX[256] = {
			0x9c,0x42,0x50,0xf4,0x91,0xef,0x98,0x7a,0x33,0x54,0x0b,0x43,0xed,0xcf,0xac,0x62,
			0x47,0x07,0xa7,0xfc,0xf3,0x73,0x17,0xba,0x83,0x59,0x3c,0x19,0xe6,0x85,0x4f,0xa8,
			0x68,0x6b,0x81,0xb2,0x71,0x64,0xda,0x8b,0xf8,0xeb,0x0f,0x4b,0x70,0x56,0x9d,0x35,
			0x1e,0x24,0x0e,0x5e,0x63,0x58,0xd1,0xa2,0x25,0x22,0x7c,0x3b,0x01,0x21,0x78,0x87,
			0xea,0xbf,0x8a,0xd2,0x40,0xc7,0x38,0xb5,0xa3,0xf7,0xf2,0xce,0xf9,0x61,0x15,0xa1,
			0xe0,0xae,0x5d,0xa4,0x9b,0x34,0x1a,0x55,0xad,0x93,0x32,0x30,0xf5,0x8c,0xb1,0xe3,
			0x1d,0xf6,0xe2,0x2e,0x82,0x66,0xca,0x60,0xc0,0x29,0x23,0xab,0x0d,0x53,0x4e,0x6f,
			0xd5,0xdb,0x37,0x45,0xde,0xfd,0x8e,0x2f,0x03,0xff,0x6a,0x72,0x6d,0x6c,0x5b,0x51,
			0xd6,0x90,0xe9,0xfe,0xcc,0xe1,0x3d,0xb7,0x16,0xb6,0x14,0xc2,0x28,0xfb,0x2c,0x05,
			0x8d,0x1b,0xaf,0x92,0xbb,0xdd,0xbc,0x7f,0x11,0xd9,0x5c,0x41,0x1f,0x10,0x5a,0xd8,
			0x0a,0xc1,0x31,0x88,0xa5,0xcd,0x7b,0xbd,0x2d,0x74,0xd0,0x12,0xb8,0xe5,0xb4,0xb0,
			0xd4,0x00,0x46,0x57,0x9f,0xd3,0x27,0x52,0x4c,0x36,0x02,0xe7,0xa0,0xc4,0xc8,0x9e,
			0xe4,0xb3,0x1c,0xa9,0xc9,0x08,0xe8,0x95,0x80,0xdf,0x94,0xfa,0x75,0x8f,0x3f,0xa6,
			0x89,0x69,0x97,0x4a,0x0c,0x96,0x77,0x7e,0x65,0xb9,0xf1,0x09,0xc5,0x6e,0xc6,0x84,
			0x18,0xf0,0x7d,0xec,0x3a,0xdc,0x4d,0x20,0x79,0xee,0x5f,0x3e,0xd7,0xcb,0x39,0x48,
			0x2b,0x67,0x9a,0x76,0x2a,0xbe,0x04,0xc3,0xaa,0x44,0x13,0x26,0x49,0x86,0x06,0x99
		};
		auto b64_enc = [](const uint8_t* d, size_t n) -> std::string {
			static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
			std::string s;
			for (size_t i = 0; i < n; i += 3) {
				uint32_t v = static_cast<uint32_t>(d[i]) << 16;
				if (i + 1 < n) v |= static_cast<uint32_t>(d[i + 1]) << 8;
				if (i + 2 < n) v |= static_cast<uint32_t>(d[i + 2]);
				s.push_back(T[(v >> 18) & 63]);
				s.push_back(T[(v >> 12) & 63]);
				s.push_back((i + 1 < n) ? T[(v >> 6) & 63] : '=');
				s.push_back((i + 2 < n) ? T[v & 63] : '=');
			}
			return s;
		};
		auto sbox32 = [](uint32_t n, uint8_t out[4]) {
			out[0] = SBOX[n & 0xFFu];
			out[1] = SBOX[(n >> 8) & 0xFFu];
			out[2] = SBOX[(n >> 16) & 0xFFu];
			out[3] = SBOX[(n >> 24) & 0xFFu];
		};

		std::vector<std::pair<std::string, std::string> > inner_e;
		inner_e.push_back(std::make_pair("uof.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\" mimetype_0001=\"vnd.uof.text\" version_0003=\"3.0\"/>"));
		inner_e.push_back(std::make_pair("_meta/meta.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<元:元数据_5200 xmlns:元=\"http://www.nits.org.cn/uof3/zh-cn/2021/metadata\">"
			"  <元:作者_5204>YozoEncAuthor</元:作者_5204>"
			"</元:元数据_5200>"));
		inner_e.push_back(std::make_pair("content.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<字:文字处理文档_4226 xmlns:字=\"http://www.nits.org.cn/uof3/zh-cn/2021/wordproc\">"
			"  <字:主体_416A><字:段落_416B><字:句_419D><字:文本串_415B>YOZO_UOF3_SM4_DECRYPT_OK</字:文本串></字:句></字:段落_416B></字:主体_416A>"
			"</字:文字处理文档_4226>"));
		std::string inner_zip = build_zip_from_entries(inner_e);

		const uint8_t pwd_salt[16] = {0x10,0x21,0x32,0x43,0x54,0x65,0x76,0x87,0x98,0xa9,0xba,0xcb,0xdc,0xed,0xfe,0x0f};
		const uint8_t enc_salt[16] = {0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99};
		const uint8_t cek[16]      = {0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10};
		const uint8_t c_ver[8]     = {0x25,0xb2,0x31,0x7a,0x0c,0xb9,0xe1,0xf6};
		const uint8_t c_key[8]     = {0x8b,0xfd,0xfe,0x85,0x30,0x61,0x34,0x4e};
		const uint8_t c_iv[8]      = {0xea,0xa4,0x69,0xe7,0x3b,0x4b,0x3e,0x79};
		const std::string pw_str = "secret123";
		std::vector<uint8_t> pw_u16;
		for (size_t i = 0; i < pw_str.size(); ++i) { pw_u16.push_back(static_cast<uint8_t>(pw_str[i])); pw_u16.push_back(0); }
		const uint32_t iters = 1000;
		SM3_CTX sm3_ctx;
		uint8_t h[32];
		sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, pwd_salt, 16); sm3_update(&sm3_ctx, pw_u16.data(), pw_u16.size()); sm3_finish(&sm3_ctx, h);
		for (uint32_t i = 0; i < iters; ++i) {
			uint8_t sb[4]; sbox32(i, sb);
			sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, sb, 4); sm3_update(&sm3_ctx, h, 32); sm3_finish(&sm3_ctx, h);
		}
		uint8_t vdig[32], kek[32], kiv[32], cipher_val[16];
		sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, h, 32); sm3_update(&sm3_ctx, c_ver, 8); sm3_finish(&sm3_ctx, vdig);
		sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, h, 32); sm3_update(&sm3_ctx, c_key, 8); sm3_finish(&sm3_ctx, kek);
		sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, h, 32); sm3_update(&sm3_ctx, c_iv, 8); sm3_finish(&sm3_ctx, kiv);
		SM4_KEY k_kek; sm4_set_encrypt_key(&k_kek, kek);
		uint8_t iv_tmp[16]; std::memcpy(iv_tmp, kiv, 16);
		sm4_cfb_encrypt(&k_kek, SM4_CFB_128, iv_tmp, cek, 16, cipher_val);

		const size_t chunk_sz = 4096u;
		uint64_t orig_len = inner_zip.size();
		size_t nchunks = (orig_len + chunk_sz - 1u) / chunk_sz;
		std::string enc_bin;
		enc_bin.resize(8u + nchunks * chunk_sz);
		for (int b = 0; b < 8; ++b)
			enc_bin[b] = static_cast<char>((orig_len >> (b * 8)) & 0xFFu);
		SM4_KEY k_cek; sm4_set_encrypt_key(&k_cek, cek);
		for (size_t c = 0; c < nchunks; ++c) {
			uint8_t in_blk[4096], out_blk[4096], sb[4], civ[32], oiv[16];
			std::memset(in_blk, 0, sizeof(in_blk));
			size_t avail = inner_zip.size() - c * chunk_sz;
			size_t take = avail > chunk_sz ? chunk_sz : avail;
			std::memcpy(in_blk, inner_zip.data() + c * chunk_sz, take);
			sbox32(static_cast<uint32_t>(c), sb);
			sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, enc_salt, 16); sm3_update(&sm3_ctx, sb, 4); sm3_finish(&sm3_ctx, civ);
			std::memcpy(oiv, civ, 16);
			sm4_ofb_encrypt(&k_cek, oiv, in_blk, chunk_sz, out_blk);
			std::memcpy(&enc_bin[8u + c * chunk_sz], out_blk, chunk_sz);
		}

		std::string enc_xml =
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<安全:安全_F800 xmlns:安全=\"http://www.nits.org.cn/uof3/zh-cn/2021/security\" xmlns:xenc=\"http://www.w3.org/2001/04/xmlenc#\" xmlns:ds=\"http://www.w3.org/2000/09/xmldsig\">"
			"<安全:加密_F80A>"
			"<ds:KeyInfo><ds:加密密钥><xenc:EncryptionMethod Algorithm=\"http://www.w3.org/2001/04/xmldsig-more#sm4\"><xenc:KeySize>128</xenc:KeySize></xenc:EncryptionMethod>"
			"<xenc:CipherData><xenc:CipherValue>" + b64_enc(cipher_val, 16) + "</xenc:CipherValue></xenc:CipherData></ds:加密密钥></ds:KeyInfo>"
			"<xenc:CipherData><xenc:CipherReference URI=\"/security/encryptedData.bin\"/></xenc:CipherData>"
			"<xenc:EncryptionProperties>"
			"<xenc:EncryptionProperty><xenc:分块大小>16</xenc:分块大小></xenc:EncryptionProperty>"
			"<xenc:EncryptionProperty><xenc:加密盐值>" + b64_enc(enc_salt, 16) + "</xenc:加密盐值></xenc:EncryptionProperty>"
			"<xenc:EncryptionProperty><xenc:迭代运算次数>1000</xenc:迭代运算次数></xenc:EncryptionProperty>"
			"<xenc:EncryptionProperty><xenc:密码盐值>" + b64_enc(pwd_salt, 16) + "</xenc:密码盐值></xenc:EncryptionProperty>"
			"<xenc:EncryptionProperty><xenc:密码校验值><ds:DigestMethod Algorithm=\"http://www.w3.org/2001/04/xmldsig-more#sm3\"/>"
			"<ds:DigestValue>" + b64_enc(vdig, 32) + "</ds:DigestValue></xenc:密码校验值></xenc:EncryptionProperty>"
			"</xenc:EncryptionProperties></安全:加密_F80A></安全:安全_F800>";

		std::vector<std::pair<std::string, std::string> > outer_e;
		outer_e.push_back(std::make_pair("uof.xml",
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?><uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\"/>"));
		outer_e.push_back(std::make_pair("security/encryption.xml", enc_xml));
		outer_e.push_back(std::make_pair("security/encryptedData.bin", enc_bin));
		ok &= assert_true(write_temp_file(p_uof3_yozo, build_zip_from_entries(outer_e)), "write Yozo UOF3 SM4 test file");

		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		DocToTextException* exc = NULL;
		doctotext_status st = DOCTOTEXT_STATUS_OK;

		DocToTextExtractedData* d0 = doctotext_process_file_ex(p_uof3_yozo.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_ENCRYPTED && d0 == NULL, "Yozo UOF3 without password -> ENCRYPTED");
		if (d0) doctotext_free_extracted_data(d0);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		doctotext_extractor_params_set_password(params, "badpass");
		DocToTextExtractedData* d1 = doctotext_process_file_ex(p_uof3_yozo.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_ENCRYPTED && d1 == NULL, "Yozo UOF3 wrong password -> ENCRYPTED");
		if (d1) doctotext_free_extracted_data(d1);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		doctotext_extractor_params_set_password(params, "secret123");
		DocToTextExtractedData* d2 = doctotext_process_file_ex(p_uof3_yozo.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d2 != NULL &&
		                  std::strstr(doctotext_extracted_data_get_text(d2), "YOZO_UOF3_SM4_DECRYPT_OK") != NULL,
		                  "Yozo UOF3 explicit password SM4 decrypt");
		if (d2) doctotext_free_extracted_data(d2);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }

		doctotext_extractor_params_set_password(params, NULL);
		doctotext_extractor_params_set_password_callback(params, &test_pw_cb, NULL);
		DocToTextExtractedData* d3 = doctotext_process_file_ex(p_uof3_yozo.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d3 != NULL &&
		                  std::strstr(doctotext_extracted_data_get_text(d3), "YOZO_UOF3_SM4_DECRYPT_OK") != NULL,
		                  "Yozo UOF3 password callback SM4 decrypt");
		if (d3) doctotext_free_extracted_data(d3);
		if (exc) { doctotext_free_exception(exc); exc = NULL; }
		doctotext_free_extractor_params(params);

		PlainTextExtractor m_ext;
		m_ext.setPassword("secret123");
		Metadata meta;
		ok &= assert_true(m_ext.extractMetadata(p_uof3_yozo, meta) && std::string(meta.author()) == "YozoEncAuthor",
		                  "Yozo UOF3 encrypted metadata extraction");

		// 10b. UOFParser::isEncryptedFile() with no/wrong/right password on Yozo SM4 and ZipCrypto UOF3
		{
			ok &= assert_true(write_temp_file(p_uof3_zip_enc, build_zip_from_entries(inner_e, "secret123")), "write ZipCrypto UOF3 test file");

			UOFParser u_none(p_uof3_yozo);
			ok &= assert_true(u_none.isEncryptedFile(), "Yozo UOF3 isEncryptedFile() no password -> true");
			UOFParser u_bad(p_uof3_yozo);
			u_bad.setPassword("badpass");
			ok &= assert_true(u_bad.isEncryptedFile(), "Yozo UOF3 isEncryptedFile() wrong password -> true");
			UOFParser u_ok(p_uof3_yozo);
			u_ok.setPassword("secret123");
			ok &= assert_true(!u_ok.isEncryptedFile(), "Yozo UOF3 isEncryptedFile() right password -> false");

			UOFParser z_none(p_uof3_zip_enc);
			ok &= assert_true(z_none.isEncryptedFile(), "ZipCrypto UOF3 isEncryptedFile() no password -> true");
			UOFParser z_bad(p_uof3_zip_enc);
			z_bad.setPassword("badpass");
			ok &= assert_true(z_bad.isEncryptedFile(), "ZipCrypto UOF3 isEncryptedFile() wrong password -> true");
			UOFParser z_ok(p_uof3_zip_enc);
			z_ok.setPassword("secret123");
			ok &= assert_true(!z_ok.isEncryptedFile(), "ZipCrypto UOF3 isEncryptedFile() right password -> false");

			// Also verify stub/unsupported encryption.xml fails with wrong & arbitrary password cleanly
			UOFParser s_bad(p_uof3_enc);
			s_bad.setPassword("secret123");
			ok &= assert_true(s_bad.isEncryptedFile(), "Unsupported UOF3 encryption.xml isEncryptedFile() -> true");
		}

		// 10c. Corrupted/truncated encryptedData.bin: wrong password -> ENCRYPTED, right password -> ERROR
		{
			std::vector<std::pair<std::string, std::string> > corrupt_e;
			corrupt_e.push_back(std::make_pair("uof.xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?><uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\"/>"));
			corrupt_e.push_back(std::make_pair("security/encryption.xml", enc_xml));
			corrupt_e.push_back(std::make_pair("security/encryptedData.bin", enc_bin.substr(0, 12)));
			ok &= assert_true(write_temp_file(p_uof3_yozo_corrupt, build_zip_from_entries(corrupt_e)), "write corrupt Yozo UOF3");

			UOFParser c_bad_u(p_uof3_yozo_corrupt);
			c_bad_u.setPassword("badpass");
			ok &= assert_true(c_bad_u.isEncryptedFile(), "Corrupt Yozo UOF3 isEncryptedFile() wrong password -> true");
			UOFParser c_ok_u(p_uof3_yozo_corrupt);
			c_ok_u.setPassword("secret123");
			ok &= assert_true(!c_ok_u.isEncryptedFile(), "Corrupt Yozo UOF3 isEncryptedFile() right password -> false");

			DocToTextExtractorParams* cp = doctotext_create_extractor_params();
			DocToTextException* cexc = NULL;
			doctotext_status cst = DOCTOTEXT_STATUS_OK;

			doctotext_extractor_params_set_password(cp, "badpass");
			DocToTextExtractedData* cd_bad = doctotext_process_file_ex(p_uof3_yozo_corrupt.c_str(), cp, &cst, &cexc);
			ok &= assert_true(cst == DOCTOTEXT_STATUS_ENCRYPTED && cd_bad == NULL, "Corrupt Yozo UOF3 wrong password -> ENCRYPTED");
			if (cd_bad) doctotext_free_extracted_data(cd_bad);
			if (cexc) { doctotext_free_exception(cexc); cexc = NULL; }

			doctotext_extractor_params_set_password(cp, "secret123");
			DocToTextExtractedData* cd_ok = doctotext_process_file_ex(p_uof3_yozo_corrupt.c_str(), cp, &cst, &cexc);
			ok &= assert_true(cst == DOCTOTEXT_STATUS_ERROR && cd_ok == NULL, "Corrupt Yozo UOF3 right password -> ERROR (not ENCRYPTED)");
			if (cd_ok) doctotext_free_extracted_data(cd_ok);
			if (cexc) { doctotext_free_exception(cexc); cexc = NULL; }
			doctotext_free_extractor_params(cp);
		}

		// 10d. Non-ASCII UTF-8 BMP + surrogate-pair emoji password ("密码🔑123")
		{
			const char* utf8_pw = "\xE5\xAF\x86\xE7\xA0\x81\xF0\x9F\x94\x91" "123";
			const uint8_t pw_u16_exp[] = {
				0xC6, 0x5B, // U+5BC6 '密'
				0x01, 0x78, // U+7801 '码'
				0x3D, 0xD8, // high surrogate for U+1F511 '🔑'
				0x11, 0xDD, // low surrogate for U+1F511 '🔑'
				0x31, 0x00, 0x32, 0x00, 0x33, 0x00 // "123"
			};
			uint8_t uh[32], uvdig[32], ukek[32], ukiv[32], ucval[16];
			sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, pwd_salt, 16); sm3_update(&sm3_ctx, pw_u16_exp, sizeof(pw_u16_exp)); sm3_finish(&sm3_ctx, uh);
			for (uint32_t i = 0; i < iters; ++i) {
				uint8_t sb[4]; sbox32(i, sb);
				sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, sb, 4); sm3_update(&sm3_ctx, uh, 32); sm3_finish(&sm3_ctx, uh);
			}
			sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, uh, 32); sm3_update(&sm3_ctx, c_ver, 8); sm3_finish(&sm3_ctx, uvdig);
			sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, uh, 32); sm3_update(&sm3_ctx, c_key, 8); sm3_finish(&sm3_ctx, ukek);
			sm3_init(&sm3_ctx); sm3_update(&sm3_ctx, uh, 32); sm3_update(&sm3_ctx, c_iv, 8); sm3_finish(&sm3_ctx, ukiv);
			SM4_KEY uk_kek; sm4_set_encrypt_key(&uk_kek, ukek);
			uint8_t uiv_tmp[16]; std::memcpy(uiv_tmp, ukiv, 16);
			sm4_cfb_encrypt(&uk_kek, SM4_CFB_128, uiv_tmp, cek, 16, ucval);

			std::string u_enc_xml =
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<安全:安全_F800 xmlns:安全=\"http://www.nits.org.cn/uof3/zh-cn/2021/security\" xmlns:xenc=\"http://www.w3.org/2001/04/xmlenc#\" xmlns:ds=\"http://www.w3.org/2000/09/xmldsig\">"
				"<安全:加密_F80A>"
				"<ds:KeyInfo><ds:加密密钥><xenc:EncryptionMethod Algorithm=\"http://www.w3.org/2001/04/xmldsig-more#sm4\"><xenc:KeySize>128</xenc:KeySize></xenc:EncryptionMethod>"
				"<xenc:CipherData><xenc:CipherValue>" + b64_enc(ucval, 16) + "</xenc:CipherValue></xenc:CipherData></ds:加密密钥></ds:KeyInfo>"
				"<xenc:CipherData><xenc:CipherReference URI=\"/security/encryptedData.bin\"/></xenc:CipherData>"
				"<xenc:EncryptionProperties>"
				"<xenc:EncryptionProperty><xenc:分块大小>16</xenc:分块大小></xenc:EncryptionProperty>"
				"<xenc:EncryptionProperty><xenc:加密盐值>" + b64_enc(enc_salt, 16) + "</xenc:EncryptionProperty>"
				"<xenc:EncryptionProperty><xenc:迭代运算次数>1000</xenc:迭代运算次数></xenc:EncryptionProperty>"
				"<xenc:EncryptionProperty><xenc:密码盐值>" + b64_enc(pwd_salt, 16) + "</xenc:密码盐值></xenc:EncryptionProperty>"
				"<xenc:EncryptionProperty><xenc:密码校验值><ds:DigestMethod Algorithm=\"http://www.w3.org/2001/04/xmldsig-more#sm3\"/>"
				"<ds:DigestValue>" + b64_enc(uvdig, 32) + "</ds:DigestValue></xenc:密码校验值></xenc:EncryptionProperty>"
				"</xenc:EncryptionProperties></安全:加密_F80A></安全:安全_F800>";

			std::vector<std::pair<std::string, std::string> > u8_outer;
			u8_outer.push_back(std::make_pair("uof.xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?><uof:UOF_0000 xmlns:uof=\"http://www.nits.org.cn/uof3/zh-cn/2021/uof\"/>"));
			u8_outer.push_back(std::make_pair("security/encryption.xml", u_enc_xml));
			u8_outer.push_back(std::make_pair("security/encryptedData.bin", enc_bin));
			ok &= assert_true(write_temp_file(p_uof3_yozo_utf8, build_zip_from_entries(u8_outer)), "write UTF-8 password Yozo UOF3");

			DocToTextExtractorParams* up = doctotext_create_extractor_params();
			DocToTextException* uexc = NULL;
			doctotext_status ust = DOCTOTEXT_STATUS_OK;

			doctotext_extractor_params_set_password(up, "badpass");
			DocToTextExtractedData* ud_bad = doctotext_process_file_ex(p_uof3_yozo_utf8.c_str(), up, &ust, &uexc);
			ok &= assert_true(ust == DOCTOTEXT_STATUS_ENCRYPTED && ud_bad == NULL, "UTF-8 Yozo UOF3 wrong password -> ENCRYPTED");
			if (ud_bad) doctotext_free_extracted_data(ud_bad);
			if (uexc) { doctotext_free_exception(uexc); uexc = NULL; }

			doctotext_extractor_params_set_password(up, utf8_pw);
			DocToTextExtractedData* ud_ok = doctotext_process_file_ex(p_uof3_yozo_utf8.c_str(), up, &ust, &uexc);
			ok &= assert_true(ust == DOCTOTEXT_STATUS_OK && ud_ok != NULL &&
			                  std::strstr(doctotext_extracted_data_get_text(ud_ok), "YOZO_UOF3_SM4_DECRYPT_OK") != NULL,
			                  "UTF-8 multibyte + surrogate password Yozo UOF3 decrypt");
			if (ud_ok) doctotext_free_extracted_data(ud_ok);
			if (uexc) { doctotext_free_exception(uexc); uexc = NULL; }
			doctotext_free_extractor_params(up);
		}
	}

	std::remove(p_ofd.c_str());
	std::remove(p_uof3.c_str());
	std::remove(p_uof1.c_str());
	std::remove(p_uof3_enc.c_str());
	std::remove(p_ofd_enc.c_str());
	std::remove(p_ofd_empty.c_str());
	std::remove(p_ofd_ctm.c_str());
	std::remove(p_uof3_oob.c_str());
	std::remove(p_zip_bomb.c_str());
	std::remove(p_uof3_yozo.c_str());
	std::remove(p_uof3_zip_enc.c_str());
	std::remove(p_uof3_yozo_corrupt.c_str());
	std::remove(p_uof3_yozo_utf8.c_str());

	// 8. XPS (UTF-16LE + RenderTransform + {} escape + NavigateUri + core.xml + ImageBrush OCR) & OpenXPS
	{
		const std::string xps_buf = build_rich_xps();
		const std::string xps_enc_buf = build_rich_xps("xpssecret");
		const std::string oxps_buf = build_openxps_doc();
		const std::string p_xps = "/tmp/test_rich_xps.bin";
		const std::string p_xps_enc = "/tmp/test_enc_xps.xps";
		const std::string p_oxps = "/tmp/test_openxps.bin";
		ok &= assert_true(write_temp_file(p_xps, xps_buf), "write temp xps");
		ok &= assert_true(write_temp_file(p_xps_enc, xps_enc_buf), "write temp xps_enc");
		ok &= assert_true(write_temp_file(p_oxps, oxps_buf), "write temp oxps");

		doctotext_parser_type xpt = DOCTOTEXT_PARSER_AUTO;
		int xenc = 0;
		ok &= assert_true(doctotext_parser_type_by_file_extension("doc.xps", &xpt) == 1 && xpt == DOCTOTEXT_PARSER_XPS, "ext .xps");
		ok &= assert_true(doctotext_parser_type_by_file_extension("doc.oxps", &xpt) == 1 && xpt == DOCTOTEXT_PARSER_XPS, "ext .oxps");
		ok &= assert_true(std::strcmp(doctotext_parser_type_name(DOCTOTEXT_PARSER_XPS), "XPS") == 0, "XPS parser name");
		ok &= assert_true(doctotext_probe_file(p_xps.c_str(), &xpt, &xenc) == 1 && xpt == DOCTOTEXT_PARSER_XPS && xenc == 0, "probe XPS renamed .bin");
		ok &= assert_true(doctotext_probe_file(p_oxps.c_str(), &xpt, &xenc) == 1 && xpt == DOCTOTEXT_PARSER_XPS && xenc == 0, "probe OpenXPS renamed .bin");
		ok &= assert_true(doctotext_probe_file(p_xps_enc.c_str(), &xpt, &xenc) == 1 && xpt == DOCTOTEXT_PARSER_XPS && xenc == 1, "probe encrypted XPS");
		ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(xps_buf.data(), xps_buf.size(), &xpt) == 1 && xpt == DOCTOTEXT_PARSER_XPS, "buffer sniff XPS");
		ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(oxps_buf.data(), oxps_buf.size(), &xpt) == 1 && xpt == DOCTOTEXT_PARSER_XPS, "buffer sniff OpenXPS");

		int xps_img_calls = 0;
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_extractor_params_set_parse_document_images(params, 1);
		doctotext_extractor_params_set_image_parser_callback(params, &test_image_cb, &xps_img_calls);
		DocToTextException* exc = NULL;
		doctotext_status st = DOCTOTEXT_STATUS_OK;
		DocToTextExtractedData* data = doctotext_process_file_ex(p_xps.c_str(), params, &st, &exc);
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && data != NULL && exc == NULL, "rich XPS status OK");
		std::string txt = data ? doctotext_extracted_data_get_text(data) : "";
		ok &= assert_true(xps_img_calls == 1, "XPS ImageBrush callback called once (thumbnail skipped)");
		size_t p_first = txt.find("{XPS_FIRST_ROW}");
		size_t p_left = txt.find("XPS_LEFT");
		size_t p_right = txt.find("XPS_RIGHT");
		size_t p_bot = txt.find("XPS_BOTTOM");
		ok &= assert_true(p_first != std::string::npos && p_left != std::string::npos &&
		                  p_right != std::string::npos && p_bot != std::string::npos, "XPS tokens & {} escape");
		ok &= assert_true(p_first < p_left && p_left < p_right && p_right < p_bot, "XPS RenderTransform reading order");
		ok &= assert_true(txt.find("MCE_FALLBACK_OK") != std::string::npos &&
		                  txt.find("UNSUPPORTED_X3D_SKIP") == std::string::npos,
		                  "XPS MCE AlternateContent selects Fallback cleanly");
		ok &= assert_true(txt.find("XPS_DOC2_PAGE") != std::string::npos, "XPS multi-FixedDocument extraction");
		ok &= assert_true(txt.find("[IMG:Resources/scan page.png:") != std::string::npos,
		                  "XPS ColorConvertedBitmap + %20 URI unescape OCR");
		size_t lc = data ? doctotext_extracted_data_get_links_count(data) : 0;
		DocToTextLink** lks = data ? doctotext_extracted_data_get_links(data) : NULL;
		bool found_xps_link = false;
		for (size_t li = 0; li < lc && lks; ++li)
		{
			DocToTextLink* lk = lks[li];
			if (lk && std::strcmp(doctotext_link_get_url(lk), "https://example.org/xps-link") == 0)
				found_xps_link = true;
		}
		ok &= assert_true(found_xps_link, "XPS FixedPage.NavigateUri extracted");
		if (data) doctotext_free_extracted_data(data);
		if (exc) doctotext_free_exception(exc);
		doctotext_free_extractor_params(params);

		PlainTextExtractor ext;
		Metadata meta;
		ok &= assert_true(ext.extractMetadata(p_xps, meta), "XPS extractMetadata");
		ok &= assert_true(std::string(meta.author()) == "XpsAuthor", "XPS author");
		ok &= assert_true(meta.pageCount() == 2, "XPS multi-doc pageCount");
		ok &= assert_true(meta.hasField("title") && std::string(meta.getField("title").getString()) == "XpsTitle", "XPS title");

		std::string oxps_txt;
		ok &= assert_true(ext.processFile(p_oxps, oxps_txt) && oxps_txt.find("OXPS_TEXT_OK") != std::string::npos, "OpenXPS extraction");

		// Verify embedded XPS (including renamed .bin) inside OFD <Attachments> triggers EmbeddedObjectExtractor -> XPSParser + ImageBrush OCR
		{
			std::vector<std::pair<std::string, std::string> > host_entries;
			host_entries.push_back(std::make_pair("OFD.xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<ofd:OFD xmlns:ofd=\"http://www.ofdspec.org/2016\" DocType=\"OFD\" Version=\"1.1\">"
				"<ofd:DocBody><ofd:DocInfo/><ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>"));
			host_entries.push_back(std::make_pair("Doc_0/Document.xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<ofd:Document xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Pages>"
				"<ofd:Page ID=\"1\" BaseLoc=\"Pages/Page_0/Content.xml\"/>"
				"</ofd:Pages><ofd:Attachments>Attachments.xml</ofd:Attachments></ofd:Document>"));
			host_entries.push_back(std::make_pair("Doc_0/Pages/Page_0/Content.xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<ofd:Page xmlns:ofd=\"http://www.ofdspec.org/2016\"><ofd:Content><ofd:Layer ID=\"1\">"
				"<ofd:TextObject Boundary=\"10 10 80 6\" Size=\"5\"><ofd:TextCode X=\"0\" Y=\"4\">OFD_HOST_BODY</ofd:TextCode></ofd:TextObject>"
				"</ofd:Layer></ofd:Content></ofd:Page>"));
			host_entries.push_back(std::make_pair("Doc_0/Attachments.xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<ofd:Attachments xmlns:ofd=\"http://www.ofdspec.org/2016\">"
				"<ofd:Attachment Name=\"nested.bin\"><ofd:FileLoc>Attach/nested.bin</ofd:FileLoc></ofd:Attachment>"
				"</ofd:Attachments>"));
			host_entries.push_back(std::make_pair("Doc_0/Attach/nested.bin", xps_buf));
			const std::string host_ofd = build_zip_from_entries(host_entries);

			int emb_img_calls = 0;
			DocToTextExtractorParams* eparams = doctotext_create_extractor_params();
			doctotext_extractor_params_set_parse_embedded_files(eparams, 1);
			doctotext_extractor_params_set_parse_document_images(eparams, 1);
			doctotext_extractor_params_set_image_parser_callback(eparams, &test_image_cb, &emb_img_calls);
			doctotext_status est = DOCTOTEXT_STATUS_OK;
			DocToTextExtractedData* edata = doctotext_process_file_from_buffer_ex(
				host_ofd.data(), host_ofd.size(), eparams, &est, NULL);
			std::string etxt = edata ? doctotext_extracted_data_get_text(edata) : "";
			ok &= assert_true(est == DOCTOTEXT_STATUS_OK && edata != NULL, "OFD+embedded XPS status OK");
			ok &= assert_true(etxt.find("OFD_HOST_BODY") != std::string::npos &&
			                  etxt.find("XPS_DOC2_PAGE") != std::string::npos &&
			                  etxt.find("[IMG:Resources/scan page.png:") != std::string::npos &&
			                  emb_img_calls == 1,
			                  "OFD embedded renamed XPS text + ImageBrush OCR");
			if (edata) doctotext_free_extracted_data(edata);
			doctotext_free_extractor_params(eparams);
		}

		// Verify MXDC-style RenderTransform + Indices exact widths, omitted-space recovery, and RTL gap spacing
		{
			std::vector<std::pair<std::string, std::string> > sp_entries;
			sp_entries.push_back(std::make_pair("[Content_Types].xml",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
				"<Default Extension=\"fdseq\" ContentType=\"application/vnd.ms-package.xps-fixeddocumentsequence+xml\"/>"
				"<Default Extension=\"fdoc\" ContentType=\"application/vnd.ms-package.xps-fixeddocument+xml\"/>"
				"<Default Extension=\"fpage\" ContentType=\"application/vnd.ms-package.xps-fixedpage+xml\"/>"
				"</Types>"));
			sp_entries.push_back(std::make_pair("_rels/.rels",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
				"<Relationship Type=\"http://schemas.microsoft.com/xps/2005/06/fixedrepresentation\" Target=\"/FixedDocumentSequence.fdseq\" Id=\"R1\"/>"
				"</Relationships>"));
			sp_entries.push_back(std::make_pair("FixedDocumentSequence.fdseq",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<FixedDocumentSequence xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
				"<DocumentReference Source=\"/Documents/1/FixedDocument.fdoc\"/>"
				"</FixedDocumentSequence>"));
			sp_entries.push_back(std::make_pair("Documents/1/FixedDocument.fdoc",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<FixedDocument xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
				"<PageContent Source=\"/Documents/1/Pages/1.fpage\"/>"
				"</FixedDocument>"));
			sp_entries.push_back(std::make_pair("Documents/1/Pages/1.fpage",
				"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
				"<FixedPage Width=\"793.76\" Height=\"1122.56\" xmlns=\"http://schemas.microsoft.com/xps/2005/06\">"
				// Proportional scaled word-by-word line (gap 0.25-0.29 em < 0.30, underestimated only if 0.55 used)
				"<Glyphs RenderTransform=\"0.0356188,0,0,0.0356188,0,0\" FontUri=\"/F1.odttf\" FontRenderingEmSize=\"327.68\" "
				"OriginX=\"4577.28\" OriginY=\"1000\" Indices=\"70,45;82,52;90,70;82,52;85,32;78,52;72,52;85,33;86\" UnicodeString=\"coworkers\"/>"
				"<Glyphs RenderTransform=\"0.0356188,0,0,0.0356188,0,0\" FontUri=\"/F1.odttf\" FontRenderingEmSize=\"327.68\" "
				"OriginX=\"6091.2\" OriginY=\"1000\" Indices=\"68,53;69,53;82,53;88,53;87\" UnicodeString=\"about\"/>"
				"<Glyphs RenderTransform=\"0.0356188,0,0,0.0356188,0,0\" FontUri=\"/F1.odttf\" FontRenderingEmSize=\"327.68\" "
				"OriginX=\"6985.12\" OriginY=\"1000\" Indices=\"92,42;82,54;88,53;85\" UnicodeString=\"your\"/>"
				// Omitted spaces inside single UnicodeString (baseline 'e'=52 vs 'e'=80, 'm'=87 vs 'm'=114)
				"<Glyphs RenderTransform=\"0.0356188,0,0,0.0356188,0,0\" FontUri=\"/F1.odttf\" FontRenderingEmSize=\"327.68\" "
				"OriginX=\"1000\" OriginY=\"2500\" "
				"Indices=\"38,59;82,52;81,54;73,30;76,25;85,33;80,114;68,53;83,53;83,53;82,52;76,25;81,53;87,32;80,87;72,52;81,54;87\" "
				"UnicodeString=\"Confirmappointment\"/>"
				"<Glyphs RenderTransform=\"0.0356188,0,0,0.0356188,0,0\" FontUri=\"/F1.odttf\" FontRenderingEmSize=\"327.68\" "
				"OriginX=\"1000\" OriginY=\"4000\" "
				"Indices=\"72,52;80,87;68\" UnicodeString=\"ema\"/>"
				// LTR-ordered Hebrew + Latin fragments + intra-run space
				"<Glyphs FontUri=\"/F2.odttf\" FontRenderingEmSize=\"15\" OriginX=\"100\" OriginY=\"300\" "
				"Indices=\"10,48;11,48;12,78;13,48;14\" UnicodeString=\"תירבה\"/>"
				"<Glyphs FontUri=\"/F2.odttf\" FontRenderingEmSize=\"15\" OriginX=\"100\" OriginY=\"330\" "
				"Indices=\"10,48;11,48;12,48;13,48;14\" UnicodeString=\"תוצרא\"/>"
				"<Glyphs FontUri=\"/F2.odttf\" FontRenderingEmSize=\"15\" OriginX=\"100\" OriginY=\"360\" "
				"Indices=\"10,48;11,48;12,78;13,48;14\" UnicodeString=\"ילמםו\"/>"
				"<Glyphs FontUri=\"/F2.odttf\" FontRenderingEmSize=\"15\" OriginX=\"146\" OriginY=\"360\" "
				"Indices=\"20,70;21,60;22\" UnicodeString=\"USA\"/>"
				"</FixedPage>"));

			const std::string sp_xps = build_zip_from_entries(sp_entries);
			DocToTextExtractorParams* sp_params = doctotext_create_extractor_params();
			doctotext_status sp_st = DOCTOTEXT_STATUS_OK;
			DocToTextExtractedData* sp_data = doctotext_process_file_from_buffer_ex(
				sp_xps.data(), sp_xps.size(), sp_params, &sp_st, NULL);
			std::string sp_txt = sp_data ? doctotext_extracted_data_get_text(sp_data) : "";
			ok &= assert_true(sp_st == DOCTOTEXT_STATUS_OK && sp_data != NULL, "MXDC spacing XPS status OK");
			ok &= assert_true(sp_txt.find("coworkers about your") != std::string::npos,
			                  "XPS Indices exact width preserves proportional word gaps");
			ok &= assert_true(sp_txt.find("Confirm appointment") != std::string::npos,
			                  "XPS per-glyph baseline recovers omitted intra-run spaces including wide m");
			ok &= assert_true(sp_txt.find("תיר בה") != std::string::npos &&
			                  sp_txt.find("ילמ םו USA") != std::string::npos,
			                  "XPS RTL intra-run + fragment gap spacing preserved");
			if (sp_data) doctotext_free_extracted_data(sp_data);
			doctotext_free_extractor_params(sp_params);
		}

		std::remove(p_xps.c_str());
		std::remove(p_xps_enc.c_str());
		std::remove(p_oxps.c_str());
	}

	// 9. OfficeXML (Word 2003 WordML + wx:sect + delText + hlink + binData PNG OCR, Excel 2003 SpreadsheetML, Flat OPC pkg:package)
	{
		const std::string p_wml = "/tmp/test_word2003.xml";
		const std::string p_sml = "/tmp/test_excel2003.xml";
		const std::string p_fopc = "/tmp/test_flatopc.xml";
		const std::string p_plain = "/tmp/test_plain_config.xml";

		const std::string tiny_png_b64 =
			"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=";
		const std::string wordml =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
			"<?mso-application progid=\"Word.Document\"?>\r\n"
			"<w:wordDocument xmlns:w=\"http://schemas.microsoft.com/office/word/2003/wordml\" "
			"xmlns:wx=\"http://schemas.microsoft.com/office/word/2003/auxHint\" "
			"xmlns:v=\"urn:schemas-microsoft-com:vml\" "
			"xmlns:o=\"urn:schemas-microsoft-com:office:office\">"
			"<o:DocumentProperties><o:Author>WmlAuthor</o:Author><o:Title>WmlTitle</o:Title>"
			"<o:Created>2024-03-04T05:06:07Z</o:Created></o:DocumentProperties>"
			"<w:body><wx:sect>"
			"<w:p><w:r><w:t>WML_BODY_LINE1</w:t></w:r><w:del><w:r><w:delText>WML_DELETED_SKIP</w:delText></w:r></w:del></w:p>"
			"<w:p><w:hlink w:dest=\"https://example.org/wml-link\"><w:r><w:t>WML_LINK_TXT</w:t></w:r></w:hlink></w:p>"
			"<w:tbl><w:tr><w:tc><w:p><w:r><w:t>CellA</w:t></w:r></w:p></w:tc><w:tc><w:p><w:r><w:t>CellB</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
			"<w:p><w:r><w:pict><w:binData w:name=\"wordml://02000001.png\">" + tiny_png_b64 + "</w:binData>"
			"<v:imagedata src=\"wordml://02000001.png\"/></w:pict></w:r></w:p>"
			"</wx:sect></w:body></w:wordDocument>";

		const std::string excelml =
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
			"<?mso-application progid=\"Excel.Sheet\"?>\n"
			"<Workbook xmlns=\"urn:schemas-microsoft-com:office:spreadsheet\" xmlns:ss=\"urn:schemas-microsoft-com:office:spreadsheet\">"
			"<DocumentProperties xmlns=\"urn:schemas-microsoft-com:office:office\"><Author>SmlAuthor</Author></DocumentProperties>"
			"<Worksheet ss:Name=\"MainSheet\"><Table>"
			"<Row><Cell><Data ss:Type=\"String\">SML_COL1</Data></Cell><Cell ss:Index=\"3\" ss:HRef=\"https://example.org/sml\"><Data ss:Type=\"String\">SML_COL3</Data></Cell></Row>"
			"</Table></Worksheet></Workbook>";

		const std::string flatopc =
			"<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
			"<?mso-application progid=\"Word.Document\"?>\n"
			"<pkg:package xmlns:pkg=\"http://schemas.microsoft.com/office/2006/xmlPackage\">"
			"<pkg:part pkg:name=\"/_rels/.rels\" pkg:contentType=\"application/vnd.openxmlformats-package.relationships+xml\"><pkg:xmlData>"
			"<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
			"<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
			"<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>"
			"</Relationships></pkg:xmlData></pkg:part>"
			"<pkg:part pkg:name=\"/word/document.xml\" pkg:contentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"><pkg:xmlData>"
			"<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
			"<w:body><w:p><w:r><w:t>FLATOPC_BODY_2026</w:t></w:r><w:r><w:drawing><a:blip r:embed=\"rImg1\"/></w:drawing></w:r></w:p></w:body></w:document>"
			"</pkg:xmlData></pkg:part>"
			"<pkg:part pkg:name=\"/word/_rels/document.xml.rels\" pkg:contentType=\"application/vnd.openxmlformats-package.relationships+xml\"><pkg:xmlData>"
			"<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
			"<Relationship Id=\"rImg1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"media/image1.png\"/>"
			"</Relationships></pkg:xmlData></pkg:part>"
			"<pkg:part pkg:name=\"/docProps/core.xml\" pkg:contentType=\"application/vnd.openxmlformats-package.core-properties+xml\"><pkg:xmlData>"
			"<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
			"<dc:creator>FlatOpcAuthor</dc:creator></cp:coreProperties>"
			"</pkg:xmlData></pkg:part>"
			"<pkg:part pkg:name=\"/word/media/image1.png\" pkg:contentType=\"image/png\"><pkg:binaryData>" + tiny_png_b64 + "</pkg:binaryData></pkg:part>"
			"</pkg:package>";

		const std::string plain_xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><config><port>8080</port></config>";

		ok &= assert_true(write_temp_file(p_wml, wordml), "write temp wordml");
		ok &= assert_true(write_temp_file(p_sml, excelml), "write temp spreadsheetml");
		ok &= assert_true(write_temp_file(p_fopc, flatopc), "write temp flatopc");
		ok &= assert_true(write_temp_file(p_plain, plain_xml), "write temp plain xml");

		doctotext_parser_type pt = DOCTOTEXT_PARSER_AUTO;
		int enc = 0;
		ok &= assert_true(std::strcmp(doctotext_parser_type_name(DOCTOTEXT_PARSER_OFFICEXML), "OFFICEXML") == 0, "OFFICEXML parser name");
		ok &= assert_true(doctotext_probe_file(p_wml.c_str(), &pt, &enc) == 1 && pt == DOCTOTEXT_PARSER_OFFICEXML && enc == 0, "probe Word2003 ML");
		ok &= assert_true(doctotext_probe_file(p_sml.c_str(), &pt, &enc) == 1 && pt == DOCTOTEXT_PARSER_OFFICEXML && enc == 0, "probe Excel2003 ML");
		ok &= assert_true(doctotext_probe_file(p_fopc.c_str(), &pt, &enc) == 1 && pt == DOCTOTEXT_PARSER_OFFICEXML && enc == 0, "probe Flat OPC");
		ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(plain_xml.data(), plain_xml.size(), &pt) == 0, "plain config XML not misidentified");

		int wml_imgs = 0;
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_extractor_params_set_parse_document_images(params, 1);
		doctotext_extractor_params_set_image_parser_callback(params, &test_image_cb, &wml_imgs);
		doctotext_status st = DOCTOTEXT_STATUS_OK;
		DocToTextExtractedData* wd = doctotext_process_file_ex(p_wml.c_str(), params, &st, NULL);
		std::string wt = wd ? doctotext_extracted_data_get_text(wd) : "";
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && wd != NULL, "Word2003 ML extraction OK");
		ok &= assert_true(wt.find("WML_BODY_LINE1") != std::string::npos &&
		                  wt.find("WML_DELETED_SKIP") == std::string::npos &&
		                  wt.find("CellA\tCellB") != std::string::npos &&
		                  wt.find("WmlAuthor") == std::string::npos &&
		                  wt.find("[IMG:wordml://02000001.png:") != std::string::npos &&
		                  wml_imgs == 1,
		                  "Word2003 ML body, table, deleted exclusion, no meta leak, binData OCR");
		bool found_wml_link = false;
		size_t wlc = wd ? doctotext_extracted_data_get_links_count(wd) : 0;
		DocToTextLink** wlks = wd ? doctotext_extracted_data_get_links(wd) : NULL;
		for (size_t li = 0; li < wlc && wlks; ++li)
		{
			if (wlks[li] && std::strcmp(doctotext_link_get_url(wlks[li]), "https://example.org/wml-link") == 0)
				found_wml_link = true;
		}
		ok &= assert_true(found_wml_link, "Word2003 ML hlink extracted");
		if (wd) doctotext_free_extracted_data(wd);

		DocToTextExtractedData* sd = doctotext_process_file_ex(p_sml.c_str(), params, &st, NULL);
		std::string stxt = sd ? doctotext_extracted_data_get_text(sd) : "";
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && sd != NULL &&
		                  stxt.find("MainSheet") != std::string::npos &&
		                  stxt.find("SML_COL1\t\tSML_COL3") != std::string::npos,
		                  "Excel2003 SpreadsheetML sparse columns");
		if (sd) doctotext_free_extracted_data(sd);

		int fopc_imgs = 0;
		doctotext_extractor_params_set_image_parser_callback(params, &test_image_cb, &fopc_imgs);
		DocToTextExtractedData* fd = doctotext_process_file_ex(p_fopc.c_str(), params, &st, NULL);
		std::string ftxt = fd ? doctotext_extracted_data_get_text(fd) : "";
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && fd != NULL &&
		                  ftxt.find("FLATOPC_BODY_2026") != std::string::npos &&
		                  ftxt.find("[IMG:word/media/image1.png:") != std::string::npos &&
		                  fopc_imgs == 1,
		                  "Flat OPC text and media OCR");
		if (fd) doctotext_free_extracted_data(fd);
		doctotext_free_extractor_params(params);

		PlainTextExtractor ext;
		Metadata wm, fm;
		ok &= assert_true(ext.extractMetadata(p_wml, wm) && std::string(wm.author()) == "WmlAuthor" &&
		                  wm.hasField("title") && std::string(wm.getField("title").getString()) == "WmlTitle",
		                  "Word2003 ML metadata");
		ok &= assert_true(ext.extractMetadata(p_fopc, fm) && std::string(fm.author()) == "FlatOpcAuthor",
		                  "Flat OPC metadata");

		std::remove(p_wml.c_str());
		std::remove(p_sml.c_str());
		std::remove(p_fopc.c_str());
		std::remove(p_plain.c_str());
	}

	// 10. CEBXParser (Founder @XDA container, ZLIB streams, StructureRoot + PageBlock fallback,
	//     Cover exclusion, Image OCR, URI link, Metadata, incremental Entry, and Encryption detection)
	{
		struct XdaItemSpec
		{
			uint8_t op; // 1=New, 2=Append, 3=Replace, 4=Delete
			std::string path;
			std::string payload;
			bool encrypted_ecs;
		};
		auto zlib_compress_str = [](const std::string& raw) -> std::string {
			uLongf dest_len = compressBound(static_cast<uLong>(raw.size()));
			std::string out(dest_len, '\0');
			if (compress2(reinterpret_cast<Bytef*>(&out[0]), &dest_len,
			              reinterpret_cast<const Bytef*>(raw.data()),
			              static_cast<uLong>(raw.size()), Z_BEST_COMPRESSION) != Z_OK)
			{
				return "";
			}
			out.resize(dest_len);
			return out;
		};
		auto build_xda = [&](const std::vector<std::vector<XdaItemSpec> >& batches) -> std::string {
			std::string out;
			// XDA Header (26 bytes with BitsParam=4)
			out += "@XDA";
			out.append(10, '\0');
			out.push_back(1); // MajorVersion=1
			out.push_back(0); // MinorVersion=0
			push_u32_le(out, static_cast<uint32_t>(batches.size()));
			out.push_back(0); // EntryNameTableType
			out.push_back(4); // BitsParam=4
			push_u32_le(out, 26u);

			size_t next_patch_pos = 0;
			for (size_t b = 0; b < batches.size(); ++b)
			{
				uint32_t entry_off = static_cast<uint32_t>(out.size());
				if (next_patch_pos != 0)
				{
					out[next_patch_pos + 0] = static_cast<char>(entry_off & 0xFF);
					out[next_patch_pos + 1] = static_cast<char>((entry_off >> 8) & 0xFF);
					out[next_patch_pos + 2] = static_cast<char>((entry_off >> 16) & 0xFF);
					out[next_patch_pos + 3] = static_cast<char>((entry_off >> 24) & 0xFF);
				}
				const std::vector<XdaItemSpec>& items = batches[b];
				std::string nt_raw;
				push_u32_le(nt_raw, static_cast<uint32_t>(items.size()));
				for (size_t i = 0; i < items.size(); ++i)
				{
					push_u32_le(nt_raw, static_cast<uint32_t>(i + 1u));
					nt_raw.append(12, '\0');
					nt_raw += items[i].path;
					nt_raw.push_back('\0');
				}
				std::string nt_z = zlib_compress_str(nt_raw);

				std::string bs_data = "C.BS";
				std::string il_raw;
				for (size_t i = 0; i < items.size(); ++i)
				{
					uint32_t item_off = static_cast<uint32_t>(bs_data.size());
					il_raw.push_back(static_cast<char>(items[i].op & 0x0Fu));
					push_u32_le(il_raw, item_off);
					push_u32_le(il_raw, static_cast<uint32_t>(i + 1u));
					il_raw.append(12, '\0');

					if (items[i].op != 4u)
					{
						std::string stream_payload = items[i].encrypted_ecs
							? items[i].payload
							: zlib_compress_str(items[i].payload);
						bs_data.push_back(0); // CheckSum
						push_u32_le(bs_data, static_cast<uint32_t>(stream_payload.size()));
						if (items[i].encrypted_ecs)
							bs_data.push_back(static_cast<char>(0x80u));
						else
							bs_data.push_back(0x02); // ZLIB
						bs_data.push_back(static_cast<char>(0xFFu));
						bs_data += stream_payload;
					}
				}
				// End operator
				il_raw.push_back(0x0F);
				push_u32_le(il_raw, 0u);
				il_raw.append(16, '\0');
				std::string il_z = zlib_compress_str(il_raw);

				uint32_t entry_len = static_cast<uint32_t>(37u + nt_z.size() + il_z.size());
				uint32_t bs_off = entry_off + entry_len;
				out += "C.En";
				push_u32_le(out, entry_len);
				push_u32_le(out, bs_off);
				next_patch_pos = out.size();
				push_u32_le(out, 0u); // Next placeholder
				out.push_back(0x03);   // Compress NT + IL
				out.append(16, '\0');  // CheckSum
				push_u32_le(out, static_cast<uint32_t>(nt_z.size()));
				out += nt_z;
				out += il_z;
				out += bs_data;
			}
			return out;
		};

		const std::string p_cebx = "/tmp/doctotext_unit_sample.cebx";
		const std::string p_cebx_enc_ecs = "/tmp/doctotext_unit_enc_ecs.cebx";
		const std::string p_cebx_enc_sec = "/tmp/doctotext_unit_enc_sec.cebx";
		const std::string dummy_png("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16);

		std::vector<XdaItemSpec> batch1 = {
			{1, "/__main.xml",
			 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			 "<__main Version=\"1.2\" PhysicalModel=\"XDA\" SubsetType=\"CEBX_Full\">"
			 "<DocBody><DocInfo><Title>CebxManualTitle</Title><Author>CebxAuthor</Author>"
			 "<CreatorInfo><Creator>TestMaker</Creator><CreationDate>2026-12-19</CreationDate></CreatorInfo>"
			 "<Cover>/DocInfoCover.png</Cover></DocInfo>"
			 "<DocRoot>/Doc_1/Document.xml</DocRoot></DocBody></__main>", false},
			{1, "/DocInfoCover.png", dummy_png, false},
			{1, "/Doc_1/Document.xml",
			 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			 "<Document><Pages><PageSet Count=\"1\"><Page ID=\"2\" BaseLoc=\"Page_1/Content.xml\"/></PageSet></Pages>"
			 "<StructureRoot>StructureRoot.xml</StructureRoot></Document>", false},
			{1, "/Doc_1/StructureRoot.xml",
			 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			 "<StructureRoot><Story Name=\"S1\"><Section Name=\"Sec1\">"
			 "<Paragraph Name=\"P1\"><Fragment PageID=\"2\"><Marker Type=\"Tab\" Value=\"1\"/>"
			 "<Piece><ReferenceBlockList>[5]</ReferenceBlockList></Piece></Fragment></Paragraph>"
			 "</Section></Story></StructureRoot>", false},
			{1, "/Doc_1/Page_1/Content.xml",
			 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			 "<Page><PageRes>PageRes_1.xml</PageRes><Content><Layer>"
			 "<PageBlock ID=\"5\"><PageObject ID=\"4\" BaseRef=\"7\"/></PageBlock>"
			 "<PageBlock ID=\"99\"><PageObject ID=\"98\" BaseRef=\"77\"/></PageBlock>"
			 "</Layer><Actions><Action Event=\"LMD\"><URI URI=\"https://example.org/cebx\"/></Action></Actions>"
			 "</Content></Page>", false},
			{1, "/Doc_1/Page_1/PageRes_1.xml",
			 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			 "<Res BaseLoc=\"Res\"><Texts>"
			 "<Text ID=\"7\"><TextCode x=\"10\" y=\"20\">Stale</TextCode></Text>"
			 "<Text ID=\"77\"><TextCode x=\"10\" y=\"60\">Unlinked</TextCode><TextCode x=\"30\">Block</TextCode></Text>"
			 "</Texts><Images><Image ID=\"10\"><Data><ImageFile>page_scan.png</ImageFile></Data></Image></Images></Res>", false},
			{1, "/Doc_1/Page_1/Res/Page_Scan.PNG", dummy_png, false}
		};
		// Incremental Entry 2 updates PageRes_1.xml with updated text and exercises multi-Entry linking
		// plus case-insensitive VFS image lookup and <Cover> exclusion.
		std::vector<XdaItemSpec> batch2 = {
			{3, "/Doc_1/Page_1/PageRes_1.xml",
			 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			 "<Res BaseLoc=\"Res\"><Texts>"
			 "<Text ID=\"7\"><TextCode x=\"10\" y=\"20\">CebxStruct</TextCode><TextCode x=\"40\">Para</TextCode></Text>"
			 "<Text ID=\"77\"><TextCode x=\"10\" y=\"60\">Unlinked</TextCode><TextCode x=\"30\">Block</TextCode></Text>"
			 "</Texts><Images>"
			 "<Image ID=\"9\"><Data><ImageFile>/docinfocover.png</ImageFile></Data></Image>"
			 "<Image ID=\"10\"><Data><ImageFile>page_scan.png</ImageFile></Data></Image>"
			 "</Images></Res>", false}
		};
		{
			std::string bytes = build_xda({batch1, batch2});
			std::FILE* fp = std::fopen(p_cebx.c_str(), "wb");
			ok &= assert_true(fp != NULL && std::fwrite(bytes.data(), 1, bytes.size(), fp) == bytes.size(), "write cebx");
			if (fp) (void)std::fclose(fp);
		}

		// Encrypted variant 1: ECS 0x80
		{
			std::vector<XdaItemSpec> enc_batch = {
				{1, "/__main.xml", "cipherbytes", true}
			};
			std::string bytes = build_xda({enc_batch});
			std::FILE* fp = std::fopen(p_cebx_enc_ecs.c_str(), "wb");
			ok &= assert_true(fp != NULL && std::fwrite(bytes.data(), 1, bytes.size(), fp) == bytes.size(), "write enc ecs cebx");
			if (fp) (void)std::fclose(fp);
		}
		// Encrypted variant 2: LocalSecurity XML
		{
			std::vector<XdaItemSpec> sec_batch = {
				{1, "/__main.xml",
				 "<?xml version=\"1.0\" encoding=\"UTF-8\"?><__main Version=\"1.2\" PhysicalModel=\"XDA\">"
				 "<DocBody><DocRoot>/Doc_1/Document.xml</DocRoot></DocBody></__main>", false},
				{1, "/Doc_1/Document.xml",
				 "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Document><Security><LocalSecurity/></Security>"
				 "<Pages><PageSet Count=\"1\"><Page ID=\"2\" BaseLoc=\"Page_1/Content.xml\"/></PageSet></Pages></Document>", false}
			};
			std::string bytes = build_xda({sec_batch});
			std::FILE* fp = std::fopen(p_cebx_enc_sec.c_str(), "wb");
			ok &= assert_true(fp != NULL && std::fwrite(bytes.data(), 1, bytes.size(), fp) == bytes.size(), "write enc sec cebx");
			if (fp) (void)std::fclose(fp);
		}

		struct CebxImgCtx
		{
			std::vector<std::string> seen_names;
		} img_ctx;
		auto img_cb = [](const std::string& name, const char*, size_t, void* ud) -> std::string {
			CebxImgCtx* c = static_cast<CebxImgCtx*>(ud);
			c->seen_names.push_back(name);
			return "CebxImageOcrToken";
		};

		PlainTextExtractor ext;
		ext.setParseDocumentImages(true);
		ext.setImageParserCallback(img_cb, &img_ctx);
		PlainTextExtractor::ParserType pt = PlainTextExtractor::PARSER_AUTO;
		ok &= assert_true(ext.parserTypeByFileContent(p_cebx, pt) && pt == PlainTextExtractor::PARSER_CEBX,
		                  "CEBX content sniffing");

		std::string cebx_txt;
		ok &= assert_true(ext.processFile(p_cebx, cebx_txt), "CEBX processFile");
		ok &= assert_true(cebx_txt.find("CebxStructPara") != std::string::npos, "CEBX StructureRoot incremental text");
		ok &= assert_true(cebx_txt.find("UnlinkedBlock") != std::string::npos, "CEBX unvisited PageBlock fallback");
		ok &= assert_true(cebx_txt.find("CebxImageOcrToken") != std::string::npos, "CEBX page image OCR");
		ok &= assert_true(img_ctx.seen_names.size() == 1 && img_ctx.seen_names[0].find("page_scan.png") != std::string::npos,
		                  "CEBX Cover thumbnail excluded from OCR (case-insensitive)");

		const std::string p_cebx_enc_main = "/tmp/doctotext_unit_enc_main.cebx";
		{
			std::vector<XdaItemSpec> main_sec_batch = {
				{1, "/__main.xml",
				 "<?xml version=\"1.0\" encoding=\"UTF-8\"?><__main Version=\"1.2\" PhysicalModel=\"XDA\">"
				 "<DocBody><Security><DRMSecurity/></Security><DocRoot>/Doc_1/Document.xml</DocRoot></DocBody></__main>", false}
			};
			std::string bytes = build_xda({main_sec_batch});
			std::FILE* fp = std::fopen(p_cebx_enc_main.c_str(), "wb");
			ok &= assert_true(fp != NULL && std::fwrite(bytes.data(), 1, bytes.size(), fp) == bytes.size(), "write enc main cebx");
			if (fp) (void)std::fclose(fp);
		}

		std::vector<Link> links;
		ext.getParsedLinks(links);
		bool found_uri = false;
		for (size_t i = 0; i < links.size(); ++i)
		{
			if (std::string(links[i].getLinkUrl()) == "https://example.org/cebx")
				found_uri = true;
		}
		ok &= assert_true(found_uri, "CEBX URI hyperlink extraction");

		Metadata cm;
		ok &= assert_true(ext.extractMetadata(p_cebx, cm), "CEBX extractMetadata");
		ok &= assert_true(std::string(cm.author()) == "CebxAuthor", "CEBX author metadata");
		ok &= assert_true(cm.pageCount() == 1, "CEBX page count metadata");

		// Encryption detection (both ECS 0x80 and LocalSecurity XML) via C API
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_status st1 = DOCTOTEXT_STATUS_OK;
		doctotext_status st2 = DOCTOTEXT_STATUS_OK;
		doctotext_status st3 = DOCTOTEXT_STATUS_OK;
		ok &= assert_true(doctotext_process_file_ex(p_cebx_enc_ecs.c_str(), params, &st1, NULL) == NULL &&
		                  st1 == DOCTOTEXT_STATUS_ENCRYPTED,
		                  "CEBX ECS 0x80 -> DOCTOTEXT_STATUS_ENCRYPTED");
		ok &= assert_true(doctotext_process_file_ex(p_cebx_enc_sec.c_str(), params, &st2, NULL) == NULL &&
		                  st2 == DOCTOTEXT_STATUS_ENCRYPTED,
		                  "CEBX LocalSecurity -> DOCTOTEXT_STATUS_ENCRYPTED");
		ok &= assert_true(doctotext_process_file_ex(p_cebx_enc_main.c_str(), params, &st3, NULL) == NULL &&
		                  st3 == DOCTOTEXT_STATUS_ENCRYPTED,
		                  "CEBX __main DRMSecurity -> DOCTOTEXT_STATUS_ENCRYPTED");
		doctotext_free_extractor_params(params);

		(void)std::remove(p_cebx.c_str());
		(void)std::remove(p_cebx_enc_ecs.c_str());
		(void)std::remove(p_cebx_enc_sec.c_str());
		(void)std::remove(p_cebx_enc_main.c_str());
	}

	// 11. Extended archive extension + magic content detection (buffer & file, incl. ISO 9660 0x8001)
	{
		const char* arch_exts[] = {
			"sample.bz", "sample.tbz", "sample.lzma", "sample.tzma", "sample.lz",
			"sample.tlz", "sample.Z", "sample.iso", "sample.jar", "sample.war",
			"sample.ear", "sample.a", "sample.ar"
		};
		for (size_t i = 0; i < sizeof(arch_exts) / sizeof(arch_exts[0]); ++i)
		{
			doctotext_parser_type pt = DOCTOTEXT_PARSER_AUTO;
			const std::string msg = std::string("archive ext ") + arch_exts[i];
			ok &= assert_true(doctotext_parser_type_by_file_extension(arch_exts[i], &pt) == 1 &&
			                  pt == DOCTOTEXT_PARSER_ARCHIVE,
			                  msg.c_str());
		}

		// Buffer sniffing: LZIP, UNIX compress (.Z), UNIX ar (!<arch>\n), LZMA-alone, ISO 9660 (CD001 @ 0x8001)
		const unsigned char lzip_hdr[] = {'L', 'Z', 'I', 'P', 0x01, 0x0C, 0x00};
		const unsigned char z_hdr[] = {0x1F, 0x9D, 0x90, 0x50, 0xC2, 0xE0, 0x41, 0x52};
		const unsigned char ar_hdr[] = {'!', '<', 'a', 'r', 'c', 'h', '>', '\n', 'f', 'o', 'o'};
		const unsigned char lzma_hdr[] = {
			0x5D, 0x00, 0x00, 0x80, 0x00, 0xFF, 0xFF, 0xFF,
			0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x28, 0x18
		};
		std::string iso_buf(0x8008u, '\0');
		iso_buf[0x8000u] = 0x01;
		iso_buf[0x8001u] = 'C';
		iso_buf[0x8002u] = 'D';
		iso_buf[0x8003u] = '0';
		iso_buf[0x8004u] = '0';
		iso_buf[0x8005u] = '1';
		iso_buf[0x8006u] = 0x01;

		struct MagicCase { const char* name; const void* data; size_t len; };
		const MagicCase magic_cases[] = {
			{"LZIP", lzip_hdr, sizeof(lzip_hdr)},
			{"UNIX compress .Z", z_hdr, sizeof(z_hdr)},
			{"UNIX ar", ar_hdr, sizeof(ar_hdr)},
			{"LZMA-alone", lzma_hdr, sizeof(lzma_hdr)},
			{"ISO 9660", iso_buf.data(), iso_buf.size()},
		};
		for (size_t i = 0; i < sizeof(magic_cases) / sizeof(magic_cases[0]); ++i)
		{
			doctotext_parser_type pt = DOCTOTEXT_PARSER_AUTO;
			const std::string msg = std::string("buffer content sniff ") + magic_cases[i].name;
			ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(
			                      static_cast<const char*>(magic_cases[i].data),
			                      magic_cases[i].len, &pt) == 1 &&
			                  pt == DOCTOTEXT_PARSER_ARCHIVE,
			                  msg.c_str());
		}

		// File-mode ISO 9660 probe (seeks past 512-byte initial read to 0x8001)
		const std::string p_iso_probe = "/tmp/doctotext_unit_probe_iso.bin";
		{
			std::FILE* fp = std::fopen(p_iso_probe.c_str(), "wb");
			ok &= assert_true(fp != NULL && std::fwrite(iso_buf.data(), 1, iso_buf.size(), fp) == iso_buf.size(),
			                  "write probe iso");
			if (fp) (void)std::fclose(fp);
		}
		doctotext_parser_type pt_iso_file = DOCTOTEXT_PARSER_AUTO;
		ok &= assert_true(doctotext_parser_type_by_file_content(p_iso_probe.c_str(), &pt_iso_file) == 1 &&
		                  pt_iso_file == DOCTOTEXT_PARSER_ARCHIVE,
		                  "file content sniff ISO 9660 without .iso extension");
		(void)std::remove(p_iso_probe.c_str());

		// Test all 26 real archive fixture files in tests/archives/ (by extension, file content, extensionless copy, and buffer)
		const char* real_archives[] = {
			"archives/sample.7z", "archives/sample.a", "archives/sample.ar",
			"archives/sample.bz", "archives/sample.bz2", "archives/sample.ear",
			"archives/sample.gz", "archives/sample.iso", "archives/sample.jar",
			"archives/sample.lz", "archives/sample.lzma", "archives/sample.tar",
			"archives/sample.tar.bz", "archives/sample.tar.lz", "archives/sample.tar.lzma",
			"archives/sample.tar.Z", "archives/sample.tbz", "archives/sample.tbz2",
			"archives/sample.tgz", "archives/sample.tlz", "archives/sample.txz",
			"archives/sample.tzma", "archives/sample.war", "archives/sample.xz",
			"archives/sample.Z", "archives/sample.zip"
		};
		for (size_t i = 0; i < sizeof(real_archives) / sizeof(real_archives[0]); ++i)
		{
			const char* fpath = real_archives[i];
			doctotext_parser_type pt_ext = DOCTOTEXT_PARSER_AUTO;
			const std::string msg_ext = std::string("real archive ext ") + fpath;
			ok &= assert_true(doctotext_parser_type_by_file_extension(fpath, &pt_ext) == 1 &&
			                  pt_ext == DOCTOTEXT_PARSER_ARCHIVE,
			                  msg_ext.c_str());

			doctotext_parser_type pt_file = DOCTOTEXT_PARSER_AUTO;
			const std::string msg_file = std::string("real archive file sniff ") + fpath;
			ok &= assert_true(doctotext_parser_type_by_file_content(fpath, &pt_file) == 1 &&
			                  pt_file == DOCTOTEXT_PARSER_ARCHIVE,
			                  msg_file.c_str());

			std::FILE* fp = std::fopen(fpath, "rb");
			ok &= assert_true(fp != NULL, (std::string("open archive fixture ") + fpath).c_str());
			if (fp)
			{
				std::string bytes;
				char chunk[4096];
				size_t n = 0;
				while ((n = std::fread(chunk, 1, sizeof(chunk), fp)) > 0)
					bytes.append(chunk, n);
				(void)std::fclose(fp);

				doctotext_parser_type pt_buf = DOCTOTEXT_PARSER_AUTO;
				const std::string msg_buf = std::string("real archive buffer sniff ") + fpath;
				ok &= assert_true(!bytes.empty() &&
				                  doctotext_parser_type_by_file_content_from_buffer(bytes.data(), bytes.size(), &pt_buf) == 1 &&
				                  pt_buf == DOCTOTEXT_PARSER_ARCHIVE,
				                  msg_buf.c_str());

				// Copy to extensionless path to prove detection does not depend on file extension
				const std::string p_noext = "/tmp/doctotext_arch_noext_probe.bin";
				std::FILE* outfp = std::fopen(p_noext.c_str(), "wb");
				if (outfp)
				{
					(void)std::fwrite(bytes.data(), 1, bytes.size(), outfp);
					(void)std::fclose(outfp);
					doctotext_parser_type pt_noext = DOCTOTEXT_PARSER_AUTO;
					const std::string msg_noext = std::string("real archive no-ext probe ") + fpath;
					ok &= assert_true(doctotext_parser_type_by_file_content(p_noext.c_str(), &pt_noext) == 1 &&
					                  pt_noext == DOCTOTEXT_PARSER_ARCHIVE,
					                  msg_noext.c_str());
					(void)std::remove(p_noext.c_str());
				}
			}
		}

		// Boundary checks:
		// 1) Minimal 3-byte UNIX compress stream must reach archive detection without RTF short-read abort
		const unsigned char z_min_3b[] = {0x1F, 0x9D, 0x90};
		doctotext_parser_type pt_z3 = DOCTOTEXT_PARSER_AUTO;
		ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(
		                      reinterpret_cast<const char*>(z_min_3b), sizeof(z_min_3b), &pt_z3) == 1 &&
		                  pt_z3 == DOCTOTEXT_PARSER_ARCHIVE,
		                  "minimal 3-byte UNIX compress .Z detected as archive");

		// 2) Invalid LZW max-bits header (0x00 < 9) must NOT be misclassified as .Z archive
		const unsigned char z_bad_bits[] = {0x1F, 0x9D, 0x00, 0x50, 0x01, 0x02};
		doctotext_parser_type pt_zbad = DOCTOTEXT_PARSER_AUTO;
		ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(
		                      reinterpret_cast<const char*>(z_bad_bits), sizeof(z_bad_bits), &pt_zbad) == 0,
		                  "invalid LZW max-bits not misclassified as archive");

		// 3) Directory containing a dot with extensionless filename must not classify from directory name
		doctotext_parser_type pt_dir_dot = DOCTOTEXT_PARSER_AUTO;
		ok &= assert_true(doctotext_parser_type_by_file_extension("/tmp/dir.tar/no_extension_file", &pt_dir_dot) == 1 &&
		                  pt_dir_dot == DOCTOTEXT_PARSER_AUTO,
		                  "directory dot with extensionless file stays PARSER_AUTO");

		// Ensure ordinary plain text is NOT misclassified as archive
		const char* plain = "Hello Snowrevery plain text document.";
		doctotext_parser_type pt_plain = DOCTOTEXT_PARSER_AUTO;
		ok &= assert_true(doctotext_parser_type_by_file_content_from_buffer(plain, std::strlen(plain), &pt_plain) == 0,
		                  "plain text not misclassified as archive");
	}

	// 12. UOF 1.x chunked Base64 decoding + <图:图形 图:OLE数据 / 图:其他对象> + <字:锚点><字:图形>
	{
		// 12a. UOF 1.1 with <字:锚点><字:图形 字:图形引用="OBJ00001"/></字:锚点>,
		//      图:OLE数据="OBJ00002" (2048B '=' chunked OLE2 -> Ole10Native -> PNG), 图:其他对象="OBJ00003" (EMF)
		std::string synthetic_png("\x89PNG\r\n\x1a\n", 8);
		for (size_t i = 0; i < 4300; ++i)
			synthetic_png.push_back(static_cast<char>((i * 131 + 17) & 0xFF));
		std::string ole10 = build_ole10native_stream("nested_uof.png", synthetic_png);
		std::string ole2_bin = build_minimal_ole2_with_ole10native(ole10);
		std::string emf_dummy("\x01\x00\x00\x00\x6c\x00\x00\x00", 8);
		emf_dummy.append(64, '\0');

		std::string uof1_ole =
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<uof:UOF xmlns:uof=\"http://schemas.uof.org/cn/2003/uof\" xmlns:图=\"http://schemas.uof.org/cn/2003/graph\" xmlns:字=\"http://schemas.uof.org/cn/2003/uof-wordproc\" uof:version=\"1.1\">"
			"  <uof:对象集>"
			"    <uof:其他对象 uof:标识符=\"OBJ00002\" uof:内嵌=\"false\" uof:私有类型=\"eof\"><uof:数据>" + encode_chunked_base64(ole2_bin, 2048) + "</uof:数据></uof:其他对象>"
			"    <uof:其他对象 uof:标识符=\"OBJ00003\" uof:内嵌=\"false\" uof:私有类型=\"emf\"><uof:数据>" + encode_chunked_base64(emf_dummy, 2048) + "</uof:数据></uof:其他对象>"
			"    <uof:图形 图:层次=\"2\" 图:标识符=\"OBJ00001\" 图:OLE数据=\"OBJ00002\" 图:其他对象=\"OBJ00003\"/>"
			"  </uof:对象集>"
			"  <uof:文字处理><uof:主体>"
			"    <字:段落><字:句><字:文本串>UOF_BEFORE_OLE</字:文本串><字:锚点><字:图形 字:图形引用=\"OBJ00001\"/></字:锚点></字:句></字:段落>"
			"    <字:段落><字:句><字:文本串>UOF_AFTER_OLE</字:文本串></字:句></字:段落>"
			"  </uof:主体></uof:文字处理>"
			"</uof:UOF>";

		UofCapturedImages cap_ole;
		DocToTextExtractorParams* params = doctotext_create_extractor_params();
		doctotext_extractor_params_set_parse_embedded_files(params, 1);
		doctotext_extractor_params_set_parse_document_images(params, 1);
		doctotext_extractor_params_set_image_parser_callback(params, &test_uof_capture_cb, &cap_ole);
		doctotext_status st = DOCTOTEXT_STATUS_OK;
		DocToTextExtractedData* d_ole = doctotext_process_file_from_buffer_ex(
			uof1_ole.data(), uof1_ole.size(), params, &st, NULL);
		std::string txt_ole = d_ole ? doctotext_extracted_data_get_text(d_ole) : "";
		std::string expected_ole_tag = "[IMG:nested_uof.png:" + std::to_string(synthetic_png.size()) + "]";
		size_t p_before = txt_ole.find("UOF_BEFORE_OLE");
		size_t p_img = txt_ole.find(expected_ole_tag);
		size_t p_after = txt_ole.find("UOF_AFTER_OLE");
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d_ole != NULL &&
		                  cap_ole.payloads.size() == 1 &&
		                  cap_ole.payloads[0] == synthetic_png &&
		                  p_before != std::string::npos &&
		                  p_img != std::string::npos &&
		                  p_after != std::string::npos &&
		                  p_before < p_img && p_img < p_after,
		                  "UOF 1.1 OLE数据 2048B chunked OLE2->Ole10Native PNG byte-exact OCR inline order");
		if (d_ole) doctotext_free_extracted_data(d_ole);

		// 12b. UOF 1.1 direct image via 图:其他对象="OBJ00002" (1024B '==' chunked Base64)
		std::string synthetic_jpg("\xFF\xD8\xFF\xE0", 4);
		for (size_t i = 0; i < 2500; ++i)
			synthetic_jpg.push_back(static_cast<char>((i * 73 + 9) & 0xFF));
		synthetic_jpg.append("\xFF\xD9", 2);
		std::string uof1_img =
			"<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
			"<uof:UOF xmlns:uof=\"http://schemas.uof.org/cn/2003/uof\" xmlns:图=\"http://schemas.uof.org/cn/2003/graph\" xmlns:字=\"http://schemas.uof.org/cn/2003/uof-wordproc\" uof:version=\"1.1\">"
			"  <uof:对象集>"
			"    <uof:其他对象 uof:标识符=\"OBJ00002\" uof:内嵌=\"false\" uof:公共类型=\"jpg\"><uof:数据>" + encode_chunked_base64(synthetic_jpg, 1024) + "</uof:数据></uof:其他对象>"
			"    <uof:图形 图:层次=\"2\" 图:标识符=\"OBJ00001\" 图:其他对象=\"OBJ00002\"/>"
			"  </uof:对象集>"
			"  <uof:文字处理><uof:主体>"
			"    <字:段落><字:句><字:文本串>UOF_BEFORE_IMG</字:文本串><字:锚点><字:图形 字:图形引用=\"OBJ00001\"/></字:锚点></字:句></字:段落>"
			"    <字:段落><字:句><字:文本串>UOF_AFTER_IMG</字:文本串></字:句></字:段落>"
			"  </uof:主体></uof:文字处理>"
			"</uof:UOF>";
		UofCapturedImages cap_img;
		doctotext_extractor_params_set_image_parser_callback(params, &test_uof_capture_cb, &cap_img);
		DocToTextExtractedData* d_img = doctotext_process_file_from_buffer_ex(
			uof1_img.data(), uof1_img.size(), params, &st, NULL);
		std::string txt_img = d_img ? doctotext_extracted_data_get_text(d_img) : "";
		std::string expected_jpg_tag = "[IMG:OBJ00002:" + std::to_string(synthetic_jpg.size()) + "]";
		size_t q_before = txt_img.find("UOF_BEFORE_IMG");
		size_t q_img = txt_img.find(expected_jpg_tag);
		size_t q_after = txt_img.find("UOF_AFTER_IMG");
		ok &= assert_true(st == DOCTOTEXT_STATUS_OK && d_img != NULL &&
		                  cap_img.payloads.size() == 1 &&
		                  cap_img.payloads[0] == synthetic_jpg &&
		                  q_before != std::string::npos &&
		                  q_img != std::string::npos &&
		                  q_after != std::string::npos &&
		                  q_before < q_img && q_img < q_after,
		                  "UOF 1.1 图:其他对象 1024B '==' chunked JPG byte-exact OCR inline order");
		if (d_img) doctotext_free_extracted_data(d_img);
		doctotext_free_extractor_params(params);
	}

	if (!ok)
		return 1;
	std::cout << "ofd_uof_test PASSED.\n";
	return 0;
}
