#ifndef DOCTOTEXT_ODF_DECRYPT_H
#define DOCTOTEXT_ODF_DECRYPT_H

#include "doctotext_unzip.h"
#include "poppler_decrypt.h"
#include "xml_dom_utils.h"
#include "zlib.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <map>
#include <string>
#include <vector>

namespace doctotext_odf {

namespace detail {

const size_t kMaxOdfManifestBytes = 8u * 1024u * 1024u;
const size_t kMaxOdfEncryptedEntryBytes = 64u * 1024u * 1024u;
const size_t kMaxOdfPlainEntryBytes = 128u * 1024u * 1024u;
const unsigned long kMaxOdfPbkdf2Iterations = 10000000ul;

inline void secureZero(void* ptr, size_t len)
{
	volatile unsigned char* p = reinterpret_cast<volatile unsigned char*>(ptr);
	while (len-- > 0)
		*p++ = 0;
}

inline bool secureEqual(const unsigned char* a, const unsigned char* b, size_t len)
{
	unsigned char diff = 0;
	for (size_t i = 0; i < len; ++i)
		diff |= static_cast<unsigned char>(a[i] ^ b[i]);
	return diff == 0;
}

inline std::string toLowerAscii(std::string s)
{
	for (size_t i = 0; i < s.size(); ++i)
		s[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
	return s;
}

inline std::string getXmlPropLocal(xmlNodePtr node, const char* local_name)
{
	for (xmlAttrPtr attr = node ? node->properties : NULL; attr != NULL; attr = attr->next)
	{
		if (attr->name && std::strcmp(reinterpret_cast<const char*>(attr->name), local_name) == 0)
		{
			xmlChar* val = xmlNodeListGetString(node->doc, attr->children, 1);
			if (!val)
				return "";
			std::string out(reinterpret_cast<const char*>(val));
			xmlFree(val);
			return out;
		}
	}
	return "";
}

inline xmlNodePtr findChildLocal(xmlNodePtr parent, const char* local_name)
{
	for (xmlNodePtr cur = parent ? parent->children : NULL; cur != NULL; cur = cur->next)
	{
		if (cur->type == XML_ELEMENT_NODE && cur->name &&
		    std::strcmp(reinterpret_cast<const char*>(cur->name), local_name) == 0)
			return cur;
	}
	return NULL;
}

struct HmacSha1Ctx
{
	unsigned char i_pad[64];
	unsigned char o_pad[64];

	void init(const unsigned char* key, size_t key_len)
	{
		unsigned char k_pad[64];
		std::memset(k_pad, 0, sizeof(k_pad));
		if (key_len > 64)
			poppler_sha1(key, key_len, k_pad);
		else if (key_len > 0)
			std::memcpy(k_pad, key, key_len);

		for (size_t i = 0; i < 64; ++i)
		{
			i_pad[i] = static_cast<unsigned char>(k_pad[i] ^ 0x36u);
			o_pad[i] = static_cast<unsigned char>(k_pad[i] ^ 0x5cu);
		}
		secureZero(k_pad, sizeof(k_pad));
	}

	void compute(const unsigned char* data, size_t data_len, unsigned char out20[20]) const
	{
		unsigned char inner_hash[20];
		if (data_len <= 128)
		{
			unsigned char inner[64 + 128];
			std::memcpy(inner, i_pad, 64);
			if (data_len > 0)
				std::memcpy(inner + 64, data, data_len);
			poppler_sha1(inner, 64 + data_len, inner_hash);
			secureZero(inner, 64 + data_len);
		}
		else
		{
			std::vector<unsigned char> inner(64 + data_len);
			std::memcpy(&inner[0], i_pad, 64);
			std::memcpy(&inner[64], data, data_len);
			poppler_sha1(&inner[0], inner.size(), inner_hash);
			secureZero(&inner[0], inner.size());
		}

		unsigned char outer[64 + 20];
		std::memcpy(outer, o_pad, 64);
		std::memcpy(outer + 64, inner_hash, 20);
		poppler_sha1(outer, sizeof(outer), out20);

		secureZero(inner_hash, sizeof(inner_hash));
		secureZero(outer, sizeof(outer));
	}

	void clear()
	{
		secureZero(i_pad, sizeof(i_pad));
		secureZero(o_pad, sizeof(o_pad));
	}
};

inline bool pbkdf2HmacSha1(const unsigned char* pass,
                           size_t pass_len,
                           const unsigned char* salt,
                           size_t salt_len,
                           unsigned long iterations,
                           size_t dk_len,
                           std::vector<unsigned char>& out_dk)
{
	if (iterations == 0 || iterations > kMaxOdfPbkdf2Iterations || dk_len == 0 || dk_len > 64)
		return false;

	HmacSha1Ctx ctx;
	ctx.init(pass, pass_len);
	out_dk.assign(dk_len, 0);

	unsigned char stack_msg[64];
	std::vector<unsigned char> heap_msg;
	unsigned char* msg_ptr = stack_msg;
	const size_t msg_len = salt_len + 4;
	if (msg_len > sizeof(stack_msg))
	{
		heap_msg.resize(msg_len);
		msg_ptr = &heap_msg[0];
	}
	if (salt_len > 0)
		std::memcpy(msg_ptr, salt, salt_len);

	unsigned char u[20];
	unsigned char u_next[20];
	unsigned char t[20];
	size_t generated = 0;
	for (uint32_t block_idx = 1; generated < dk_len; ++block_idx)
	{
		msg_ptr[salt_len + 0] = static_cast<unsigned char>((block_idx >> 24) & 0xffu);
		msg_ptr[salt_len + 1] = static_cast<unsigned char>((block_idx >> 16) & 0xffu);
		msg_ptr[salt_len + 2] = static_cast<unsigned char>((block_idx >> 8) & 0xffu);
		msg_ptr[salt_len + 3] = static_cast<unsigned char>(block_idx & 0xffu);

		ctx.compute(msg_ptr, msg_len, u);
		std::memcpy(t, u, 20);
		for (unsigned long iter = 1; iter < iterations; ++iter)
		{
			ctx.compute(u, 20, u_next);
			std::memcpy(u, u_next, 20);
			for (size_t j = 0; j < 20; ++j)
				t[j] ^= u[j];
		}
		size_t take = std::min(static_cast<size_t>(20), dk_len - generated);
		std::memcpy(&out_dk[generated], t, take);
		generated += take;
	}
	secureZero(u, sizeof(u));
	secureZero(u_next, sizeof(u_next));
	secureZero(t, sizeof(t));
	secureZero(stack_msg, sizeof(stack_msg));
	if (!heap_msg.empty())
		secureZero(&heap_msg[0], heap_msg.size());
	ctx.clear();
	return true;
}

struct OdfEncryptedEntry
{
	std::string full_path;
	bool has_size = false;
	size_t expected_size = 0;
	std::string checksum_type;
	std::vector<unsigned char> checksum;
	std::string algorithm_name;
	std::vector<unsigned char> iv;
	std::string kd_name;
	unsigned long iteration_count = 1024;
	size_t key_size = 0;
	std::vector<unsigned char> salt;
	std::string start_key_name;
};

inline bool parseOdfManifestEntries(const std::string& manifest_xml, std::vector<OdfEncryptedEntry>& out_entries)
{
	out_entries.clear();
	xmlDocPtr doc = xmlReadMemory(manifest_xml.data(), static_cast<int>(manifest_xml.size()),
	                              "manifest.xml", NULL,
	                              XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING);
	if (!doc)
		return false;

	xmlNodePtr root = xmlDocGetRootElement(doc);
	for (xmlNodePtr fe = root ? root->children : NULL; fe != NULL; fe = fe->next)
	{
		if (fe->type != XML_ELEMENT_NODE || !fe->name ||
		    std::strcmp(reinterpret_cast<const char*>(fe->name), "file-entry") != 0)
			continue;

		xmlNodePtr ed = findChildLocal(fe, "encryption-data");
		if (!ed)
			continue;

		OdfEncryptedEntry item;
		item.full_path = getXmlPropLocal(fe, "full-path");
		std::string size_str = getXmlPropLocal(fe, "size");
		if (!size_str.empty())
		{
			char* endptr = NULL;
			unsigned long sz = std::strtoul(size_str.c_str(), &endptr, 10);
			if (endptr && *endptr == '\0')
			{
				item.has_size = true;
				item.expected_size = static_cast<size_t>(sz);
			}
		}

		item.checksum_type = toLowerAscii(getXmlPropLocal(ed, "checksum-type"));
		std::string chk_b64 = getXmlPropLocal(ed, "checksum");
		if (!chk_b64.empty() && !doctotext::xml_dom_utils::base64Decode(chk_b64, item.checksum))
		{
			xmlFreeDoc(doc);
			return false;
		}

		xmlNodePtr algo = findChildLocal(ed, "algorithm");
		xmlNodePtr kd = findChildLocal(ed, "key-derivation");
		xmlNodePtr sk = findChildLocal(ed, "start-key-generation");
		if (!algo || !kd)
		{
			xmlFreeDoc(doc);
			return false;
		}

		item.algorithm_name = toLowerAscii(getXmlPropLocal(algo, "algorithm-name"));
		std::string iv_b64 = getXmlPropLocal(algo, "initialisation-vector");
		if (iv_b64.empty())
			iv_b64 = getXmlPropLocal(algo, "initialization-vector");
		if (!doctotext::xml_dom_utils::base64Decode(iv_b64, item.iv))
		{
			xmlFreeDoc(doc);
			return false;
		}

		item.kd_name = toLowerAscii(getXmlPropLocal(kd, "key-derivation-name"));
		std::string iter_str = getXmlPropLocal(kd, "iteration-count");
		if (!iter_str.empty())
			item.iteration_count = std::strtoul(iter_str.c_str(), NULL, 10);
		std::string ksize_str = getXmlPropLocal(kd, "key-size");
		if (!ksize_str.empty())
			item.key_size = static_cast<size_t>(std::strtoul(ksize_str.c_str(), NULL, 10));
		if (!doctotext::xml_dom_utils::base64Decode(getXmlPropLocal(kd, "salt"), item.salt))
		{
			xmlFreeDoc(doc);
			return false;
		}

		if (sk)
			item.start_key_name = toLowerAscii(getXmlPropLocal(sk, "start-key-generation-name"));

		if (!item.full_path.empty())
			out_entries.push_back(item);
	}

	xmlFreeDoc(doc);
	return true;
}

inline bool computeOdfStartKey(const std::string& password,
                               const std::string& start_key_name,
                               std::vector<unsigned char>& out_start_key)
{
	const unsigned char* pw = reinterpret_cast<const unsigned char*>(password.data());
	size_t pw_len = password.size();
	if (start_key_name.find("sha256") != std::string::npos)
	{
		out_start_key.resize(32);
		poppler_sha256(pw, pw_len, &out_start_key[0]);
		return true;
	}
	if (start_key_name.find("sha512") != std::string::npos)
	{
		out_start_key.resize(64);
		poppler_sha512(pw, pw_len, &out_start_key[0]);
		return true;
	}
	if (start_key_name.empty() || start_key_name.find("sha1") != std::string::npos)
	{
		// ODF 1.0/1.1/1.2 default start-key-generation is SHA-1 when omitted.
		out_start_key.resize(20);
		poppler_sha1(pw, pw_len, &out_start_key[0]);
		return true;
	}
	return false;
}

inline bool verifyOdfChecksum(const OdfEncryptedEntry& entry, const unsigned char* payload, size_t payload_len)
{
	if (entry.checksum.empty())
		return true;
	size_t check_len = std::min(static_cast<size_t>(1024), payload_len);
	const unsigned char* ptr = check_len > 0 ? payload : reinterpret_cast<const unsigned char*>("");

	if (entry.checksum_type.find("sha256") != std::string::npos)
	{
		if (entry.checksum.size() != 32)
			return false;
		unsigned char dig[32];
		poppler_sha256(ptr, check_len, dig);
		bool eq = secureEqual(dig, &entry.checksum[0], 32);
		secureZero(dig, sizeof(dig));
		return eq;
	}
	if (entry.checksum_type.find("sha1") != std::string::npos)
	{
		if (entry.checksum.size() != 20)
			return false;
		unsigned char dig[20];
		poppler_sha1(ptr, check_len, dig);
		bool eq = secureEqual(dig, &entry.checksum[0], 20);
		secureZero(dig, sizeof(dig));
		return eq;
	}
	return false;
}

inline bool inflateRawDeflate(const unsigned char* in_data,
                              size_t in_len,
                              size_t max_out,
                              std::string& out_plain)
{
	out_plain.clear();
	z_stream zs;
	std::memset(&zs, 0, sizeof(zs));
	if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
		return false;

	zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(in_data));
	zs.avail_in = static_cast<uInt>(in_len);

	char out_buf[8192];
	int res = Z_OK;
	bool overflow = false;
	do
	{
		zs.next_out = reinterpret_cast<Bytef*>(out_buf);
		zs.avail_out = sizeof(out_buf);
		res = inflate(&zs, Z_NO_FLUSH);
		size_t have = sizeof(out_buf) - zs.avail_out;
		if (have > 0)
		{
			if (have > max_out - out_plain.size())
			{
				overflow = true;
				break;
			}
			out_plain.append(out_buf, have);
		}
	}
	while (res == Z_OK);

	inflateEnd(&zs);
	if (overflow || res != Z_STREAM_END)
	{
		out_plain.clear();
		return false;
	}
	return true;
}

inline bool decryptSingleOdfEntry(const DocToTextUnzip& zipfile,
                                  const OdfEncryptedEntry& entry,
                                  const std::vector<unsigned char>& start_key,
                                  std::string& out_plain,
                                  bool& out_unsupported_algo)
{
	out_plain.clear();
	out_unsupported_algo = false;

	int aes_bits = 0;
	if (entry.algorithm_name.find("aes256-cbc") != std::string::npos)
		aes_bits = 256;
	else if (entry.algorithm_name.find("aes128-cbc") != std::string::npos)
		aes_bits = 128;
	else
	{
		// TODO: Support legacy OpenOffice Blowfish-CFB (urn:oasis:names:tc:opendocument:xmlns:manifest:1.0#blowfish
		// or "Blowfish CFB") and AES-192-CBC if legacy ODF 1.0/1.1 encrypted files are encountered.
		out_unsupported_algo = true;
		return false;
	}

	if (!entry.kd_name.empty() && entry.kd_name.find("pbkdf2") == std::string::npos)
	{
		out_unsupported_algo = true;
		return false;
	}

	size_t dk_len = entry.key_size > 0 ? entry.key_size : static_cast<size_t>(aes_bits / 8);
	if (dk_len != static_cast<size_t>(aes_bits / 8) || entry.iv.size() != 16 || entry.salt.empty() || start_key.empty())
	{
		out_unsupported_algo = true;
		return false;
	}

	std::string enc_bytes;
	if (!zipfile.read(entry.full_path, &enc_bytes) || enc_bytes.empty() ||
	    enc_bytes.size() > kMaxOdfEncryptedEntryBytes || (enc_bytes.size() % 16) != 0)
		return false;

	std::vector<unsigned char> derived_key;
	bool kdf_ok = pbkdf2HmacSha1(&start_key[0], start_key.size(),
	                             &entry.salt[0], entry.salt.size(),
	                             entry.iteration_count, dk_len, derived_key);
	if (!kdf_ok)
		return false;

	std::vector<unsigned char> dec(enc_bytes.size());
	bool aes_ok = poppler_aes_cbc_decrypt(&derived_key[0], aes_bits, &entry.iv[0],
	                                      reinterpret_cast<const unsigned char*>(enc_bytes.data()),
	                                      enc_bytes.size(), &dec[0]) != 0;
	secureZero(&derived_key[0], derived_key.size());
	if (!aes_ok)
	{
		secureZero(&dec[0], dec.size());
		return false;
	}

	// ODF / W3C XML-Encryption padding: final byte holds pad_len (1..16); preceding padding bytes may be random.
	// Note: ODF manifest checksum (*-1k) is computed over the first 1024 bytes of the unpadded stream.
	unsigned char pad_len = dec[dec.size() - 1];
	if (pad_len == 0 || pad_len > 16 || static_cast<size_t>(pad_len) > dec.size())
	{
		secureZero(&dec[0], dec.size());
		return false;
	}
	size_t payload_len = dec.size() - static_cast<size_t>(pad_len);
	if (!verifyOdfChecksum(entry, &dec[0], payload_len))
	{
		secureZero(&dec[0], dec.size());
		return false;
	}
	if (payload_len == 0)
	{
		secureZero(&dec[0], dec.size());
		if (entry.has_size && entry.expected_size == 0)
			return true;
		return false;
	}

	const size_t max_out = (entry.has_size && entry.expected_size > 0 && entry.expected_size < kMaxOdfPlainEntryBytes)
	                           ? std::min(kMaxOdfPlainEntryBytes, entry.expected_size + 4096u)
	                           : kMaxOdfPlainEntryBytes;
	bool inflated = inflateRawDeflate(&dec[0], payload_len, max_out, out_plain);
	if (!inflated && entry.has_size && payload_len == entry.expected_size)
	{
		// Stored uncompressed prior to encryption
		out_plain.assign(reinterpret_cast<const char*>(&dec[0]), payload_len);
		inflated = true;
	}
	secureZero(&dec[0], dec.size());
	return inflated;
}

struct StartKeyCacheGuard
{
	std::map<std::string, std::vector<unsigned char> > keys;

	const std::vector<unsigned char>* getOrCompute(const std::string& password,
	                                               const std::string& start_key_name,
	                                               bool& out_unsupported)
	{
		out_unsupported = false;
		std::map<std::string, std::vector<unsigned char> >::const_iterator it = keys.find(start_key_name);
		if (it != keys.end())
			return &it->second;
		std::vector<unsigned char> computed;
		if (!computeOdfStartKey(password, start_key_name, computed))
		{
			out_unsupported = true;
			return NULL;
		}
		std::pair<std::map<std::string, std::vector<unsigned char> >::iterator, bool> ins =
		    keys.insert(std::make_pair(start_key_name, std::vector<unsigned char>()));
		ins.first->second.swap(computed);
		return &ins.first->second;
	}

	~StartKeyCacheGuard()
	{
		for (std::map<std::string, std::vector<unsigned char> >::iterator it = keys.begin();
		     it != keys.end(); ++it)
		{
			if (!it->second.empty())
				secureZero(&it->second[0], it->second.size());
		}
	}
};

} // namespace detail

enum OdfDecryptScope
{
	ODF_DECRYPT_DOCUMENT,
	ODF_DECRYPT_METADATA_ONLY
};

inline bool decryptOdfEntriesIfNeeded(DocToTextUnzip& zipfile,
                                      bool has_password,
                                      const std::string& password,
                                      bool& out_needs_password,
                                      OdfDecryptScope scope = ODF_DECRYPT_DOCUMENT,
                                      bool* out_unsupported_algo = NULL)
{
	out_needs_password = false;
	if (out_unsupported_algo)
		*out_unsupported_algo = false;
	if (!zipfile.exists("META-INF/manifest.xml"))
		return true;

	std::string manifest;
	if (!zipfile.read("META-INF/manifest.xml", &manifest) || manifest.size() > detail::kMaxOdfManifestBytes)
		return true;
	if (manifest.find("encryption-data") == std::string::npos)
		return true;

	if (!has_password)
	{
		out_needs_password = true;
		return false;
	}

	std::vector<detail::OdfEncryptedEntry> entries;
	if (!detail::parseOdfManifestEntries(manifest, entries) || entries.empty())
	{
		out_needs_password = true;
		return false;
	}

	// Verify password against the primary entry for the requested scope first so wrong dictionary candidates fail fast.
	size_t probe_idx = 0;
	const std::string primary_target = (scope == ODF_DECRYPT_METADATA_ONLY) ? "meta.xml" : "content.xml";
	for (size_t i = 0; i < entries.size(); ++i)
	{
		if (entries[i].full_path == primary_target)
		{
			probe_idx = i;
			break;
		}
		if (entries[i].full_path == "content.xml" ||
		    entries[i].full_path == "styles.xml" ||
		    entries[i].full_path == "meta.xml")
			probe_idx = i;
	}

	detail::StartKeyCacheGuard start_key_cache;
	bool unsupported = false;
	const std::vector<unsigned char>* probe_sk =
	    start_key_cache.getOrCompute(password, entries[probe_idx].start_key_name, unsupported);
	std::string probe_plain;
	if (!probe_sk || !detail::decryptSingleOdfEntry(zipfile, entries[probe_idx], *probe_sk, probe_plain, unsupported))
	{
		if (out_unsupported_algo)
			*out_unsupported_algo = unsupported;
		out_needs_password = true;
		return false;
	}
	zipfile.setOverlayEntry(entries[probe_idx].full_path, probe_plain);

	if (scope == ODF_DECRYPT_METADATA_ONLY)
		return true;

	for (size_t i = 0; i < entries.size(); ++i)
	{
		if (i == probe_idx)
			continue;
		const std::string& p = entries[i].full_path;
		if (p == "settings.xml" || p == "manifest.rdf" || p == "meta.xml")
			continue;
		bool entry_unsupported = false;
		const std::vector<unsigned char>* entry_sk =
		    start_key_cache.getOrCompute(password, entries[i].start_key_name, entry_unsupported);
		if (!entry_sk)
			continue;
		std::string plain;
		if (detail::decryptSingleOdfEntry(zipfile, entries[i], *entry_sk, plain, entry_unsupported))
			zipfile.setOverlayEntry(p, plain);
	}
	return true;
}

} // namespace doctotext_odf

#endif
