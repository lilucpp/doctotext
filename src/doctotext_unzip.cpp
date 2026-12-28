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

#include "doctotext_unzip.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "unzip.h"
#include "zlib.h"

const int CASESENSITIVITY = 1;

//data for reading from buffer (insted of file)
struct ZippedBuffer
{
	size_t m_size;
	const char* m_buffer;
	size_t m_pointer;
};

//following static functions will be used for reading from buffer:

static voidpf buffer_open(voidpf opaque, const char* filename, int mode)
{
	return (voidpf)1;	//if NULL, unzip library will consider this function has failed
}

static uLong buffer_read(voidpf opaque, voidpf stream, void* buf, uLong size)
{
	ZippedBuffer* buffer = (ZippedBuffer*)opaque;
	if (buffer->m_size < buffer->m_pointer + size)
	{
		size_t readed = buffer->m_size - buffer->m_pointer;
		memcpy(buf, buffer->m_buffer + buffer->m_pointer, readed);
		buffer->m_pointer = buffer->m_size;
		return readed;
	}
	else
	{
		memcpy(buf, buffer->m_buffer + buffer->m_pointer, size);
		buffer->m_pointer += size;
		return size;
	}
	return 0;
}

static uLong buffer_write(voidpf opaque, voidpf stream, const void* buf, uLong size)
{
	return 0;	//unimplemented, we dont need this
}

static long buffer_tell(voidpf opaque, voidpf stream)
{
	return ((ZippedBuffer*)opaque)->m_pointer;
}

static long buffer_seek(voidpf opaque, voidpf stream, uLong offset, int origin)
{
	ZippedBuffer* buffer = (ZippedBuffer*)opaque;
	size_t position;
	switch (origin)
	{
		case ZLIB_FILEFUNC_SEEK_CUR :
			position = buffer->m_pointer + offset;
			break;
		case ZLIB_FILEFUNC_SEEK_END :
			position = buffer->m_size - offset;
			break;
		case ZLIB_FILEFUNC_SEEK_SET :
			position = offset;
			break;
		default:
			return -1;
	}
	if (position > buffer->m_size)
		position = buffer->m_size;
	buffer->m_pointer = position;
	return 0;
}

static int buffer_close(voidpf opaque, voidpf stream)
{
	delete (ZippedBuffer*)opaque;
	return 0;
}

static int buffer_error(voidpf opaque, voidpf stream)
{
	return 0;	//no errors at all?
}

struct DocToTextUnzip::Implementation
{
	std::string ArchiveFileName;
	std::ostream* m_log_stream;
	unzFile ArchiveFile;
	std::map<std::string, unz_file_pos> m_directory;
	bool m_opened_for_chunks;
	bool m_from_memory_buffer;
	const char* m_buffer;
	size_t m_buffer_size;
	std::map<std::string, std::string> m_overlay;
	size_t m_overlay_chunk_offset;

	Implementation() : m_overlay_chunk_offset(0) {}
};

DocToTextUnzip::DocToTextUnzip()
{
	Impl = new Implementation();
	Impl->ArchiveFile = NULL;
	Impl->m_log_stream = &std::cerr;
	Impl->m_opened_for_chunks = false;
	Impl->m_from_memory_buffer = false;
	Impl->m_buffer = NULL;
	Impl->m_buffer_size = 0;
}

DocToTextUnzip::DocToTextUnzip(const std::string& archive_file_name)
{
	Impl = new Implementation();
	Impl->ArchiveFile = NULL;
	Impl->ArchiveFileName = archive_file_name;
	Impl->m_log_stream = &std::cerr;
	Impl->m_opened_for_chunks = false;
	Impl->m_from_memory_buffer = false;
	Impl->m_buffer = NULL;
	Impl->m_buffer_size = 0;
}

DocToTextUnzip::DocToTextUnzip(const char *buffer, size_t size)
{
	Impl = new Implementation();
	Impl->ArchiveFile = NULL;
	Impl->ArchiveFileName = "Memory buffer";
	Impl->m_log_stream = &std::cerr;
	Impl->m_opened_for_chunks = false;
	Impl->m_from_memory_buffer = true;
	Impl->m_buffer = buffer;
	Impl->m_buffer_size = size;
}

void DocToTextUnzip::setArchiveFile(const std::string &archive_file_name)
{
	Impl->ArchiveFileName = archive_file_name;
}

void DocToTextUnzip::setBuffer(const char *buffer, size_t size)
{
	Impl->m_buffer = buffer;
	Impl->m_from_memory_buffer = true;
	Impl->m_buffer_size = size;
	Impl->ArchiveFileName = "Memory buffer";
}

DocToTextUnzip::~DocToTextUnzip()
{
	delete Impl;
}

void DocToTextUnzip::setLogStream(std::ostream& log_stream)
{
	Impl->m_log_stream = &log_stream;
}

static std::string unzip_command;

void DocToTextUnzip::setUnzipCommand(const std::string& command)
{
	unzip_command = command;
}

bool DocToTextUnzip::open()
{
	if (!Impl->m_from_memory_buffer)
		Impl->ArchiveFile = unzOpen(Impl->ArchiveFileName.c_str());
	else
	{
		ZippedBuffer* buffer = new ZippedBuffer;
		buffer->m_buffer = Impl->m_buffer;
		buffer->m_size = Impl->m_buffer_size;
		buffer->m_pointer = 0;
		zlib_filefunc_def read_from_buffer_functions;
		read_from_buffer_functions.zopen_file = &buffer_open;
		read_from_buffer_functions.zread_file = &buffer_read;
		read_from_buffer_functions.zwrite_file = &buffer_write;
		read_from_buffer_functions.ztell_file = &buffer_tell;
		read_from_buffer_functions.zseek_file = &buffer_seek;
		read_from_buffer_functions.zclose_file = &buffer_close;
		read_from_buffer_functions.zerror_file = &buffer_error;
		read_from_buffer_functions.opaque = buffer;
		//this function allows us to override default behaviour (reading from hard disc)
		Impl->ArchiveFile = unzOpen2(Impl->ArchiveFileName.c_str(), &read_from_buffer_functions);
	}
	if (Impl->ArchiveFile == NULL)
	{
		unzClose(Impl->ArchiveFile);
		return false;
	}
	return true;
}

void DocToTextUnzip::close()
{
	if (Impl->ArchiveFile)
	{
		unzClose(Impl->ArchiveFile);
		Impl->ArchiveFile = NULL;
	}
	Impl->m_directory.clear();
	Impl->m_overlay.clear();
	Impl->m_overlay_chunk_offset = 0;
	Impl->m_opened_for_chunks = false;
}

void DocToTextUnzip::setOverlayEntry(const std::string& file_name, const std::string& contents)
{
	Impl->m_overlay[file_name] = contents;
}

void DocToTextUnzip::clearOverlayEntries()
{
	Impl->m_overlay.clear();
	Impl->m_overlay_chunk_offset = 0;
}

bool DocToTextUnzip::exists(const std::string& file_name) const
{
	if (Impl->m_overlay.find(file_name) != Impl->m_overlay.end())
		return true;
	return (unzLocateFile(Impl->ArchiveFile, file_name.c_str(), CASESENSITIVITY) == UNZ_OK);
}

static bool isCurrentZipEntryEncrypted(unzFile archive_file);

bool DocToTextUnzip::read(const std::string& file_name, std::string* contents, int num_of_chars) const
{
	return readWithPassword(file_name, contents, NULL, num_of_chars);
}

bool DocToTextUnzip::readWithPassword(const std::string& file_name, std::string* contents, const char* password, int num_of_chars) const
{
	if (password == NULL)
	{
		std::map<std::string, std::string>::const_iterator ov = Impl->m_overlay.find(file_name);
		if (ov != Impl->m_overlay.end())
		{
			if (num_of_chars > 0 && ov->second.size() > static_cast<size_t>(num_of_chars))
				contents->assign(ov->second, 0, static_cast<size_t>(num_of_chars));
			else
				*contents = ov->second;
			return true;
		}
	}
	#warning TODO: Add support for unzip command if Impl->m_from_memory_buffer == true
	if (unzip_command != "" && Impl->m_from_memory_buffer == false && password == NULL)
	{
		std::string temp_dir = tempnam(NULL, NULL);
		std::string cmd = unzip_command;
		size_t d_pos = cmd.find("%d");
		if (d_pos == std::string::npos)
		{
			*Impl->m_log_stream << "Unzip command must contain %d symbol.\n";
			return false;
		}
		cmd.replace(d_pos, 2, temp_dir);
		size_t a_pos = cmd.find("%a");
		if (a_pos == std::string::npos)
		{
			*Impl->m_log_stream << "Unzip command must contain %a symbol.\n";
			return false;
		}
		cmd.replace(a_pos, 2, Impl->ArchiveFileName);
		size_t f_pos = cmd.find("%f");
		if (f_pos == std::string::npos)
		{
			*Impl->m_log_stream << "Unzip command must contain %f symbol.\n";
			return false;
		}
		#ifdef WIN32
			std::string fn = file_name;
			size_t b_pos;
			while ((b_pos = fn.find('/')) != std::string::npos)
				fn.replace(b_pos, 1, "\\");
			cmd.replace(f_pos, 2, fn);
		#else
			cmd.replace(f_pos, 2, file_name);
		#endif
		cmd = cmd + " >&2";
		#ifdef WIN32
			const std::string remove_cmd = "rmdir /S /Q " + temp_dir;
		#else
			const std::string remove_cmd = "rm -rf " + temp_dir;
		#endif
		*Impl->m_log_stream << "Executing " << cmd << "\n";
		if (system(cmd.c_str()) < 0)
			return false;
		FILE* f = fopen((temp_dir + "/" + file_name).c_str(), "r");
		if (f == NULL)
		{
			*Impl->m_log_stream << "Executing " << remove_cmd << "\n";
			system(remove_cmd.c_str());
			return false;
		}
		*contents = "";
		char buffer[1024 + 1];
		int res;
		while((res = fread(buffer, sizeof(char), (num_of_chars > 0 && num_of_chars < 1024) ? num_of_chars : 1024, f)) > 0)
		{
			contents->append(buffer, res);
			if (num_of_chars > 0)
				if (contents->length() >= num_of_chars)
				{
					*contents = contents->substr(0, num_of_chars);
					break;
				}
		}
		if (res < 0)
		{
			fclose(f);
			*Impl->m_log_stream << "Executing " << remove_cmd << "\n";
			system(remove_cmd.c_str());
			return false;
		}
		fclose(f);
		*Impl->m_log_stream << "Executing " << remove_cmd << "\n";
		if (system(remove_cmd.c_str()) != 0)
			return false;
		return true;
	}

	int res;
	if (Impl->m_directory.size() > 0)
	{
		std::map<std::string, unz_file_pos>::iterator i = Impl->m_directory.find(file_name);
		if (i == Impl->m_directory.end())
			return false;
		res = unzGoToFilePos(Impl->ArchiveFile, &i->second);
	}
	else
		res = unzLocateFile(Impl->ArchiveFile, file_name.c_str(), CASESENSITIVITY);
	if (res != UNZ_OK)
		return false;

	if (password != NULL && isCurrentZipEntryEncrypted(Impl->ArchiveFile))
	{
		static const size_t kMaxEncryptedZipEntryBytes = static_cast<size_t>(128) * 1024u * 1024u;
		unz_file_info finfo;
		if (unzGetCurrentFileInfo(Impl->ArchiveFile, &finfo, NULL, 0, NULL, 0, NULL, 0) != UNZ_OK)
			return false;
		// Only Traditional PKZIP encryption (bit 0, STORE or DEFLATE) is supported here; WinZip AES (99) is unsupported.
		if ((finfo.flag & 0x1u) == 0 || (finfo.compression_method != 0 && finfo.compression_method != Z_DEFLATED))
			return false;
		if (finfo.compressed_size < 12 ||
		    finfo.compressed_size - 12u > kMaxEncryptedZipEntryBytes ||
		    finfo.uncompressed_size > kMaxEncryptedZipEntryBytes)
			return false;

		int method = 0;
		int level = 0;
		res = unzOpenCurrentFile2(Impl->ArchiveFile, &method, &level, 1 /*raw*/);
		if (res != UNZ_OK)
			return false;

		std::string raw_enc;
		raw_enc.reserve(static_cast<size_t>(finfo.compressed_size));
		char buf[4096];
		while ((res = unzReadCurrentFile(Impl->ArchiveFile, buf, sizeof(buf))) > 0)
		{
			size_t chunk = static_cast<size_t>(res);
			if (chunk > kMaxEncryptedZipEntryBytes + 12u - raw_enc.size())
			{
				unzCloseCurrentFile(Impl->ArchiveFile);
				return false;
			}
			raw_enc.append(buf, chunk);
		}
		unzCloseCurrentFile(Impl->ArchiveFile);
		if (res < 0 || raw_enc.size() < 12)
			return false;

		const z_crc_t* crc_tab = get_crc_table();
		uint32_t keys[3] = {305419896UL, 591751049UL, 878082192UL};
		auto crc32_byte = [crc_tab](uint32_t c, uint8_t b) -> uint32_t {
			return static_cast<uint32_t>(crc_tab[(c ^ b) & 0xFFU]) ^ (c >> 8);
		};
		auto update_keys = [&keys, &crc32_byte](uint8_t c) {
			keys[0] = crc32_byte(keys[0], c);
			keys[1] = (keys[1] + (keys[0] & 0xFFU)) * 134775813UL + 1UL;
			keys[2] = crc32_byte(keys[2], static_cast<uint8_t>(keys[1] >> 24));
		};
		auto decrypt_byte = [&keys]() -> uint8_t {
			uint16_t temp = static_cast<uint16_t>((keys[2] & 0xFFFFU) | 2U);
			return static_cast<uint8_t>((temp * (temp ^ 1U)) >> 8);
		};

		for (size_t i = 0; password[i] != '\0'; ++i)
			update_keys(static_cast<uint8_t>(password[i]));

		uint8_t hdr12[12];
		for (size_t i = 0; i < 12; ++i)
		{
			uint8_t c = static_cast<uint8_t>(raw_enc[i]) ^ decrypt_byte();
			update_keys(c);
			hdr12[i] = c;
		}
		uint8_t check_crc = static_cast<uint8_t>((finfo.crc >> 24) & 0xFFU);
		uint8_t check_dos = static_cast<uint8_t>((finfo.dosDate >> 8) & 0xFFU);
		if (hdr12[11] != check_crc && ((finfo.flag & 0x08u) == 0 || hdr12[11] != check_dos))
			return false;

		std::string comp_plain;
		comp_plain.resize(raw_enc.size() - 12);
		for (size_t i = 12; i < raw_enc.size(); ++i)
		{
			uint8_t c = static_cast<uint8_t>(raw_enc[i]) ^ decrypt_byte();
			update_keys(c);
			comp_plain[i - 12] = static_cast<char>(c);
		}

		std::string plain;
		const size_t max_plain_bytes = static_cast<size_t>(finfo.uncompressed_size);
		if (method == 0)
		{
			if (comp_plain.size() > kMaxEncryptedZipEntryBytes)
				return false;
			plain.swap(comp_plain);
		}
		else
		{
			z_stream zs;
			std::memset(&zs, 0, sizeof(zs));
			if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
				return false;
			zs.next_in = reinterpret_cast<Bytef*>(&comp_plain[0]);
			zs.avail_in = static_cast<uInt>(comp_plain.size());
			char out_buf[4096];
			int inf_res = Z_OK;
			bool size_exceeded = false;
			do
			{
				zs.next_out = reinterpret_cast<Bytef*>(out_buf);
				zs.avail_out = sizeof(out_buf);
				inf_res = inflate(&zs, Z_NO_FLUSH);
				size_t have = sizeof(out_buf) - zs.avail_out;
				if (have > 0)
				{
					if (have > kMaxEncryptedZipEntryBytes - plain.size() || have > max_plain_bytes - plain.size())
					{
						size_exceeded = true;
						break;
					}
					plain.append(out_buf, have);
				}
			}
			while (inf_res == Z_OK);
			inflateEnd(&zs);
			if (size_exceeded || inf_res != Z_STREAM_END)
				return false;
		}

		uint32_t actual_crc = static_cast<uint32_t>(
			crc32(0L, reinterpret_cast<const Bytef*>(plain.data()), static_cast<uInt>(plain.size())));
		if (actual_crc != finfo.crc || plain.size() != finfo.uncompressed_size)
			return false;

		if (num_of_chars > 0 && plain.size() > static_cast<size_t>(num_of_chars))
			plain.resize(static_cast<size_t>(num_of_chars));
		*contents = plain;
		return true;
	}

	res = unzOpenCurrentFile(Impl->ArchiveFile);
	if (res != UNZ_OK)
		return false;
	*contents = "";
	char buffer[1024 + 1];
	while((res = unzReadCurrentFile(Impl->ArchiveFile, buffer, (num_of_chars > 0 && num_of_chars < 1024) ? num_of_chars : 1024)) > 0)
	{
		contents->append(buffer, res);
		if (num_of_chars > 0)
			if (contents->length() >= static_cast<size_t>(num_of_chars))
			{
				contents->resize(static_cast<size_t>(num_of_chars));
				break;
			}
	}
	if (res < 0)
	{
		unzCloseCurrentFile(Impl->ArchiveFile);
		return false;
	}
	unzCloseCurrentFile(Impl->ArchiveFile);
	return true;
}

void DocToTextUnzip::closeReadingFileForChunks() const
{
	Impl->m_opened_for_chunks = false;
	Impl->m_overlay_chunk_offset = 0;
}

bool DocToTextUnzip::readChunk(const std::string& file_name, char* contents, int num_of_chars, int& readed) const
{
	if (num_of_chars < 0)
		return false;
	std::map<std::string, std::string>::const_iterator ov = Impl->m_overlay.find(file_name);
	if (ov != Impl->m_overlay.end())
	{
		if (!Impl->m_opened_for_chunks)
		{
			Impl->m_opened_for_chunks = true;
			Impl->m_overlay_chunk_offset = 0;
		}
		const size_t total = ov->second.size();
		const size_t remaining = (total > Impl->m_overlay_chunk_offset) ? (total - Impl->m_overlay_chunk_offset) : 0;
		const size_t want = static_cast<size_t>(num_of_chars);
		const size_t to_copy = remaining < want ? remaining : want;
		if (to_copy > 0)
			std::memcpy(contents, ov->second.data() + Impl->m_overlay_chunk_offset, to_copy);
		contents[to_copy] = '\0';
		readed = static_cast<int>(to_copy);
		Impl->m_overlay_chunk_offset += to_copy;
		if (readed < num_of_chars)
		{
			Impl->m_opened_for_chunks = false;
			Impl->m_overlay_chunk_offset = 0;
		}
		return true;
	}
	if (Impl->m_opened_for_chunks == false)
	{
		int res;
		if (Impl->m_directory.size() > 0)
		{
			std::map<std::string, unz_file_pos>::iterator i = Impl->m_directory.find(file_name);
			if (i == Impl->m_directory.end())
				return false;
			res = unzGoToFilePos(Impl->ArchiveFile, &i->second);
		}
		else
			res = unzLocateFile(Impl->ArchiveFile, file_name.c_str(), CASESENSITIVITY);
		if (res != UNZ_OK)
			return false;
		res = unzOpenCurrentFile(Impl->ArchiveFile);
		if (res != UNZ_OK)
			return false;
		Impl->m_opened_for_chunks = true;
	}
	readed = unzReadCurrentFile(Impl->ArchiveFile, contents, num_of_chars);
	if (readed < 0)
	{
		unzCloseCurrentFile(Impl->ArchiveFile);
		return false;
	}
	if(readed < num_of_chars)	//end of file detected
	{
		contents[readed] = '\0';
		unzCloseCurrentFile(Impl->ArchiveFile);
		Impl->m_opened_for_chunks = false;
		return true;
	}
	contents[readed] = '\0';
	return true;
}

bool DocToTextUnzip::readChunk(const std::string& file_name, std::string* contents, int num_of_chars) const
{
	std::vector<char> vcontents(num_of_chars + 1);
	int readed;
	if (!readChunk(file_name, &vcontents[0], num_of_chars, readed))
		return false;
	if (readed == 0)
		*contents = "";
	else
		contents->assign(vcontents.begin(), vcontents.begin() + readed);
	return true;
}

bool DocToTextUnzip::getFileSize(const std::string& file_name, unsigned long& file_size) const
{
	std::map<std::string, std::string>::const_iterator ov = Impl->m_overlay.find(file_name);
	if (ov != Impl->m_overlay.end())
	{
		file_size = static_cast<unsigned long>(ov->second.size());
		return true;
	}
	int res;
	unz_file_info file_info;
	if (Impl->m_directory.size() > 0)
	{
		std::map<std::string, unz_file_pos>::iterator i = Impl->m_directory.find(file_name);
		if (i == Impl->m_directory.end())
			return false;
		res = unzGoToFilePos(Impl->ArchiveFile, &i->second);
	}
	else
		res = unzLocateFile(Impl->ArchiveFile, file_name.c_str(), CASESENSITIVITY);
	if (res != UNZ_OK)
		return false;
	if (unzGetCurrentFileInfo(Impl->ArchiveFile, &file_info, NULL, 0, NULL, 0, NULL, 0) != UNZ_OK)
		return false;
	file_size = file_info.uncompressed_size;
	return true;
}

bool DocToTextUnzip::loadDirectory()
{
	Impl->m_directory.clear();
	if (unzGoToFirstFile(Impl->ArchiveFile) != UNZ_OK)
		return false;
	for (;;)
	{
		char name[1024];
		if (unzGetCurrentFileInfo(Impl->ArchiveFile, NULL, name, 1024, NULL, 0, NULL, 0) != UNZ_OK)
			return false;
		unz_file_pos pos;
		if (unzGetFilePos(Impl->ArchiveFile, &pos) != UNZ_OK)
			return false;
		Impl->m_directory[name] = pos;
		int res = unzGoToNextFile(Impl->ArchiveFile);
		if (res == UNZ_END_OF_LIST_OF_FILE)
			break;
		if (res != UNZ_OK)
			return false;
	}
	return true;
}

static bool isCurrentZipEntryEncrypted(unzFile archive_file)
{
	unz_file_info file_info;
	if (unzGetCurrentFileInfo(archive_file, &file_info, NULL, 0, NULL, 0, NULL, 0) != UNZ_OK)
		return false;
	// Standard PKZIP encryption flag (bit 0) or WinZip AES compression method (99)
	if ((file_info.flag & 0x1u) != 0 || file_info.compression_method == 99)
		return true;
	// Legacy iWork ('09) password-protected archives use Apple custom compression methods 25451/25452 (0x636b/0x636c)
	if (file_info.compression_method == 25451 || file_info.compression_method == 25452)
		return true;
	if (file_info.size_file_extra > 0 && file_info.size_file_extra <= 65536)
	{
		std::vector<unsigned char> extra(file_info.size_file_extra);
		if (unzGetCurrentFileInfo(archive_file, &file_info, NULL, 0, extra.data(), file_info.size_file_extra, NULL, 0) == UNZ_OK)
		{
			size_t pos = 0;
			while (pos + 4 <= extra.size())
			{
				uint16_t header_id = static_cast<uint16_t>(extra[pos]) |
				                     (static_cast<uint16_t>(extra[pos + 1]) << 8);
				uint16_t data_size = static_cast<uint16_t>(extra[pos + 2]) |
				                     (static_cast<uint16_t>(extra[pos + 3]) << 8);
				pos += 4;
				if (data_size > extra.size() - pos)
					break;
				if (header_id == 0x636du && data_size >= 4 && std::memcmp(&extra[pos], "iwpv", 4) == 0)
					return true;
				pos += data_size;
			}
		}
	}
	return false;
}

namespace
{
	struct ZipCursorGuard
	{
		unzFile archive;
		unz_file_pos saved_pos;
		bool has_saved;
		explicit ZipCursorGuard(unzFile f) : archive(f), has_saved(false)
		{
			if (archive)
				has_saved = (unzGetFilePos(archive, &saved_pos) == UNZ_OK);
		}
		~ZipCursorGuard()
		{
			if (archive && has_saved)
				unzGoToFilePos(archive, &saved_pos);
		}
	};
}

bool DocToTextUnzip::isEncryptedEntry(const std::string& file_name) const
{
	if (!Impl->ArchiveFile || Impl->m_opened_for_chunks)
		return false;
	ZipCursorGuard cursor_guard(Impl->ArchiveFile);
	int res;
	if (Impl->m_directory.size() > 0)
	{
		std::map<std::string, unz_file_pos>::const_iterator i = Impl->m_directory.find(file_name);
		if (i == Impl->m_directory.end())
			return false;
		unz_file_pos pos = i->second;
		res = unzGoToFilePos(Impl->ArchiveFile, &pos);
	}
	else
		res = unzLocateFile(Impl->ArchiveFile, file_name.c_str(), CASESENSITIVITY);
	if (res != UNZ_OK)
		return false;
	return isCurrentZipEntryEncrypted(Impl->ArchiveFile);
}

bool DocToTextUnzip::hasEncryptedEntries() const
{
	if (!Impl->ArchiveFile || Impl->m_opened_for_chunks)
		return false;
	ZipCursorGuard cursor_guard(Impl->ArchiveFile);
	if (unzGoToFirstFile(Impl->ArchiveFile) != UNZ_OK)
		return false;
	for (;;)
	{
		if (isCurrentZipEntryEncrypted(Impl->ArchiveFile))
			return true;
		int res = unzGoToNextFile(Impl->ArchiveFile);
		if (res == UNZ_END_OF_LIST_OF_FILE)
			break;
		if (res != UNZ_OK)
			return false;
	}
	return false;
}

bool DocToTextUnzip::getFileList(std::vector<std::string>& files)
{
	files.clear();
	if (Impl->m_directory.empty() && !loadDirectory())
		return false;
	files.reserve(Impl->m_directory.size());
	for (std::map<std::string, unz_file_pos>::const_iterator it = Impl->m_directory.begin();
	     it != Impl->m_directory.end(); ++it)
	{
		files.push_back(it->first);
	}
	return true;
}
