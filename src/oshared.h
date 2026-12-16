#ifndef DOCTOTEXT_OSHARED_H
#define DOCTOTEXT_OSHARED_H

#include <iosfwd>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "wv2/olestream.h"

namespace doctotext
{
	class Metadata;
}
class ThreadSafeOLEStorage;

using namespace doctotext;

bool parse_oshared_summary_info(ThreadSafeOLEStorage& storage, std::ostream& log_stream, Metadata& meta);
bool parse_oshared_document_summary_info(ThreadSafeOLEStorage& storage, std::ostream& log_stream, int& slide_count);
bool get_codepage_from_document_summary_info(ThreadSafeOLEStorage& storage, std::ostream& log_stream, std::string& codepage);

bool is_encrypted_offcrypto_ole(ThreadSafeOLEStorage& storage);
bool is_encrypted_offcrypto_source(const std::string& file_name, const char* buffer, size_t buffer_size);
bool is_encrypted_doc_ole(ThreadSafeOLEStorage& storage);
bool is_encrypted_ppt_ole(ThreadSafeOLEStorage& storage);

enum OffCryptoResult
{
	OFFCRYPTO_NOT_ENCRYPTED = 0,
	OFFCRYPTO_DECRYPTED = 1,
	OFFCRYPTO_NEEDS_PASSWORD = 2
};

// Detects MS-OFFCRYPTO OLE containers (EncryptionInfo + EncryptedPackage) and attempts
// decryption using either the supplied password or (when password == NULL) Office's
// built-in default password ("VelvetSweatshop").
OffCryptoResult try_decrypt_offcrypto_source(const std::string& file_name,
                                             const char* buffer,
                                             size_t buffer_size,
                                             std::string& out_decrypted_zip,
                                             std::ostream* log_stream = NULL,
                                             const char* password = NULL);

// Binary MS Office (DOC / XLS / PPT) RC4 1.1 & RC4 CryptoAPI cipher helper.
class BinaryOfficeCipher
{
	public:
		enum Mode
		{
			MODE_NONE = 0,
			MODE_RC4_STANDARD = 1,
			MODE_RC4_CRYPTOAPI = 2
		};

		BinaryOfficeCipher();
		~BinaryOfficeCipher();
		bool initFromHeaderBlob(const unsigned char* blob, size_t size, const std::string& password);
		bool isValid() const { return m_mode != MODE_NONE; }
		void deriveBlockKey(uint32_t block_index, unsigned char out_key[16], size_t& out_key_len) const;
		bool decryptChunkedStream(uint32_t block_size, const unsigned char* in_data, size_t len, unsigned char* out_data) const;

	private:
		Mode m_mode;
		int m_hash_kind; // 16 = MD5, 20 = SHA1
		size_t m_key_bytes;
		size_t m_rc4_key_len;
		unsigned char m_digest[20];
};

// Lightweight in-memory AbstractOLEStreamReader for feeding decrypted streams to parsers / wv2.
class MemoryOLEStreamReader : public wvWare::AbstractOLEStreamReader
{
	public:
		MemoryOLEStreamReader(wvWare::AbstractOLEStorage* storage, std::vector<uint8_t> data);
		MemoryOLEStreamReader(wvWare::AbstractOLEStorage* storage, const uint8_t* data, size_t size);
		~MemoryOLEStreamReader();
		bool isValid() const;
		bool seek(int offset, int whence = SEEK_SET);
		int tell() const;
		size_t size() const;
		wvWare::U8 readU8();
		wvWare::S8 readS8();
		wvWare::U16 readU16();
		wvWare::S16 readS16();
		wvWare::U32 readU32();
		wvWare::S32 readS32();
		bool read(wvWare::U8* buffer, size_t length);

	private:
		std::vector<uint8_t> m_owned;
		const uint8_t* m_ptr;
		size_t m_size;
		size_t m_pos;
		bool m_valid;
};

#endif
