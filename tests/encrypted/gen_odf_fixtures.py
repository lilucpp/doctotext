#!/usr/bin/env python3
"""Generate small deterministic encrypted ODF (.odt/.ods/.odp/.odg) test fixtures."""

import base64
import hashlib
import os
import subprocess
import zlib
import zipfile

OUT_DIR = os.path.dirname(os.path.abspath(__file__))


def encrypt_aes_cbc(key: bytes, iv: bytes, plain_xml: bytes, bits: int) -> tuple:
    raw_deflate = zlib.compressobj(level=6, wbits=-zlib.MAX_WBITS)
    comp = raw_deflate.compress(plain_xml) + raw_deflate.flush()
    # W3C XML Encryption padding: pad_len in 1..16
    pad_len = 16 - (len(comp) % 16)
    padded = comp + bytes([(i * 17 + 3) & 0xFF for i in range(pad_len - 1)]) + bytes([pad_len])
    cipher_flag = "-aes-256-cbc" if bits == 256 else "-aes-128-cbc"
    proc = subprocess.run(
        ["openssl", "enc", "-e", cipher_flag, "-nopad", "-K", key.hex(), "-iv", iv.hex()],
        input=padded,
        capture_output=True,
        check=True,
    )
    return proc.stdout, comp[:1024]


def build_encrypted_odf(
    filename: str,
    mime_type: str,
    password: str,
    content_xml: bytes,
    styles_xml: bytes,
    meta_xml: bytes,
    bits: int = 256,
    use_sha256: bool = True,
    iterations: int = 1000,
) -> None:
    entries = [
        ("content.xml", "text/xml", content_xml),
        ("styles.xml", "text/xml", styles_xml),
        ("meta.xml", "text/xml", meta_xml),
    ]
    start_key = (
        hashlib.sha256(password.encode("utf-8")).digest()
        if use_sha256
        else hashlib.sha1(password.encode("utf-8")).digest()
    )
    key_size = bits // 8
    algo_uri = (
        "http://www.w3.org/2001/04/xmlenc#aes256-cbc"
        if bits == 256
        else "http://www.w3.org/2001/04/xmlenc#aes128-cbc"
    )
    chk_uri = (
        "urn:oasis:names:tc:opendocument:xmlns:manifest:1.0#sha256-1k"
        if use_sha256
        else "urn:oasis:names:tc:opendocument:xmlns:manifest:1.0#sha1-1k"
    )
    sk_uri = "http://www.w3.org/2000/09/xmldsig#sha256" if use_sha256 else ""

    manifest_lines = [
        '<?xml version="1.0" encoding="UTF-8"?>',
        '<manifest:manifest xmlns:manifest="urn:oasis:names:tc:opendocument:xmlns:manifest:1.0" manifest:version="1.2">',
        f' <manifest:file-entry manifest:full-path="/" manifest:version="1.2" manifest:media-type="{mime_type}"/>',
    ]

    out_path = os.path.join(OUT_DIR, filename)
    with zipfile.ZipFile(out_path, "w") as zf:
        zf.writestr("mimetype", mime_type.encode("ascii"), compress_type=zipfile.ZIP_STORED)
        for idx, (name, mtype, raw) in enumerate(entries):
            seed = f"{filename}:{name}:{idx}".encode("utf-8")
            salt = hashlib.sha256(seed + b":salt").digest()[:16]
            iv = hashlib.sha256(seed + b":iv").digest()[:16]
            dk = hashlib.pbkdf2_hmac("sha1", start_key, salt, iterations, key_size)
            enc_bytes, dec_1k = encrypt_aes_cbc(dk, iv, raw, bits)
            chk = (hashlib.sha256(dec_1k).digest() if use_sha256 else hashlib.sha1(dec_1k).digest())
            zf.writestr(name, enc_bytes, compress_type=zipfile.ZIP_STORED)

            sk_tag = (
                f'\n   <manifest:start-key-generation manifest:start-key-generation-name="{sk_uri}" manifest:key-size="32"/>'
                if sk_uri
                else ""
            )
            manifest_lines.append(
                f' <manifest:file-entry manifest:full-path="{name}" manifest:media-type="{mtype}" manifest:size="{len(raw)}">\n'
                f'  <manifest:encryption-data manifest:checksum-type="{chk_uri}" manifest:checksum="{base64.b64encode(chk).decode("ascii")}">\n'
                f'   <manifest:algorithm manifest:algorithm-name="{algo_uri}" manifest:initialisation-vector="{base64.b64encode(iv).decode("ascii")}"/>\n'
                f'   <manifest:key-derivation manifest:key-derivation-name="PBKDF2" manifest:key-size="{key_size}" manifest:iteration-count="{iterations}" manifest:salt="{base64.b64encode(salt).decode("ascii")}"/>'
                f"{sk_tag}\n"
                f"  </manifest:encryption-data>\n"
                f" </manifest:file-entry>"
            )

        manifest_lines.append("</manifest:manifest>\n")
        zf.writestr("META-INF/manifest.xml", "\n".join(manifest_lines).encode("utf-8"), compress_type=zipfile.ZIP_DEFLATED)


BASE_STYLES = b'<?xml version="1.0" encoding="UTF-8"?><office:document-styles xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0"/>'
BASE_META = (
    b'<?xml version="1.0" encoding="UTF-8"?>\n'
    b"<!--LeadingMetaComment-->"
    b'<office:document-meta xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    b'xmlns:dc="http://purl.org/dc/elements/1.1/" xmlns:meta="urn:oasis:names:tc:opendocument:xmlns:meta:1.0">'
    b"<office:meta><meta:initial-creator>OdfUnitTester</meta:initial-creator></office:meta>"
    b"</office:document-meta>"
)

# 1. ODT (AES-256-CBC + SHA-256 + leading XML comment before root element)
odt_xml = (
    b'<?xml version="1.0" encoding="UTF-8"?>\n'
    b"<!--SyntheticLeadingCommentBeforeRoot-->"
    b'<office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    b'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0">'
    b"<office:body><office:text><text:p>ODF_AES256_ODT_OK</text:p></office:text></office:body>"
    b"</office:document-content>"
)
build_encrypted_odf(
    "test_odf_aes256_sha256.odt",
    "application/vnd.oasis.opendocument.text",
    "123456",
    odt_xml,
    BASE_STYLES,
    BASE_META,
    bits=256,
    use_sha256=True,
)

# 2. ODS (AES-256-CBC + SHA-256)
ods_xml = (
    b'<?xml version="1.0" encoding="UTF-8"?>'
    b'<office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    b'xmlns:table="urn:oasis:names:tc:opendocument:xmlns:table:1.0" '
    b'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0">'
    b"<office:body><office:spreadsheet><table:table><table:table-row><table:table-cell>"
    b"<text:p>ODF_AES256_ODS_OK</text:p>"
    b"</table:table-cell></table:table-row></table:table></office:spreadsheet></office:body>"
    b"</office:document-content>"
)
build_encrypted_odf(
    "test_odf_aes256_sha256.ods",
    "application/vnd.oasis.opendocument.spreadsheet",
    "123456",
    ods_xml,
    BASE_STYLES,
    BASE_META,
    bits=256,
    use_sha256=True,
)

# 3. ODP (AES-256-CBC + SHA-256 + leading comment + text:list-header)
odp_xml = (
    b'<?xml version="1.0" encoding="UTF-8"?>\n'
    b"<!--LeadingCommentODP-->"
    b'<office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    b'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    b'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0">'
    b"<office:body><office:presentation><draw:page><draw:frame><draw:text-box>"
    b"<text:list><text:list-header><text:p>ODF_AES256_ODP_OK</text:p></text:list-header></text:list>"
    b"</draw:text-box></draw:frame></draw:page></office:presentation></office:body>"
    b"</office:document-content>"
)
build_encrypted_odf(
    "test_odf_aes256_sha256.odp",
    "application/vnd.oasis.opendocument.presentation",
    "123456",
    odp_xml,
    BASE_STYLES,
    BASE_META,
    bits=256,
    use_sha256=True,
)

# 4. ODG (AES-256-CBC + SHA-256 + leading comment)
odg_xml = (
    b'<?xml version="1.0" encoding="UTF-8"?>\n'
    b"<!--LeadingCommentODG-->"
    b'<office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    b'xmlns:draw="urn:oasis:names:tc:opendocument:xmlns:drawing:1.0" '
    b'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0">'
    b"<office:body><office:drawing><draw:page><draw:frame><draw:text-box>"
    b"<text:p>ODF_AES256_ODG_OK</text:p>"
    b"</draw:text-box></draw:frame></draw:page></office:drawing></office:body>"
    b"</office:document-content>"
)
build_encrypted_odf(
    "test_odf_aes256_sha256.odg",
    "application/vnd.oasis.opendocument.graphics",
    "123456",
    odg_xml,
    BASE_STYLES,
    BASE_META,
    bits=256,
    use_sha256=True,
)

# 5. ODT (AES-128-CBC + SHA-1 default start-key + sha1-1k)
odt128_xml = (
    b'<?xml version="1.0" encoding="UTF-8"?>'
    b'<office:document-content xmlns:office="urn:oasis:names:tc:opendocument:xmlns:office:1.0" '
    b'xmlns:text="urn:oasis:names:tc:opendocument:xmlns:text:1.0">'
    b"<office:body><office:text><text:p>ODF_AES128_SHA1_OK</text:p></office:text></office:body>"
    b"</office:document-content>"
)
build_encrypted_odf(
    "test_odf_aes128_sha1.odt",
    "application/vnd.oasis.opendocument.text",
    "secret123",
    odt128_xml,
    BASE_STYLES,
    BASE_META,
    bits=128,
    use_sha256=False,
)

print("Generated 5 encrypted ODF fixtures in", OUT_DIR)
