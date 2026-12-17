#include "../build/doctotext_c_api.h"
#include "../build/formatting_style.h"
#include "../build/metadata.h"
#include "../build/plain_text_extractor.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>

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

	std::remove(p_ofd.c_str());
	std::remove(p_uof3.c_str());
	std::remove(p_uof1.c_str());
	std::remove(p_uof3_enc.c_str());
	std::remove(p_ofd_enc.c_str());
	std::remove(p_ofd_empty.c_str());
	std::remove(p_ofd_ctm.c_str());
	std::remove(p_uof3_oob.c_str());
	std::remove(p_zip_bomb.c_str());

	if (!ok)
		return 1;
	std::cout << "ofd_uof_test PASSED.\n";
	return 0;
}
