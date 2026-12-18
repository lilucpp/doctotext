#!/usr/bin/env python3
"""Generate deterministic synthetic PDF fixtures in doctotext/tests/ covering ISO 32000-1 image edge cases."""

import base64
import io
import os
import zlib
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont


FONT_PATH = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf"


def render_text_rgb(text: str, width: int = 520, height: int = 160) -> Image.Image:
    img = Image.new("RGB", (width, height), (255, 255, 255))
    draw = ImageDraw.Draw(img)
    font = ImageFont.truetype(FONT_PATH, 34) if os.path.exists(FONT_PATH) else ImageFont.load_default()
    draw.text((28, 56), text, fill=(0, 0, 0), font=font)
    return img


def encode_jpeg_bytes(img: Image.Image) -> bytes:
    buf = io.BytesIO()
    img.convert("RGB").save(buf, format="JPEG", quality=92)
    return buf.getvalue()


def encode_jp2_bytes(img: Image.Image, raw_codestream: bool = False) -> bytes:
    buf = io.BytesIO()
    img.convert("RGB").save(buf, format="JPEG2000", no_jp2=raw_codestream)
    return buf.getvalue()


def encode_packbits_rle(raw: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(raw)
    while i < n:
        run = 1
        while run < 128 and i + run < n and raw[i + run] == raw[i]:
            run += 1
        if run >= 3:
            out.append(257 - run)
            out.append(raw[i])
            i += run
        else:
            lit_start = i
            lit_len = 0
            while lit_len < 128 and i < n:
                if i + 2 < n and raw[i] == raw[i + 1] == raw[i + 2] and lit_len > 0:
                    break
                i += 1
                lit_len += 1
            out.append(lit_len - 1)
            out.extend(raw[lit_start : lit_start + lit_len])
    out.append(128)
    return bytes(out)


def encode_png_predictor15(raw: bytes, width: int, colors: int) -> bytes:
    stride = width * colors
    height = len(raw) // stride
    prev = bytes(stride)
    out = bytearray()
    for y in range(height):
        row = raw[y * stride : (y + 1) * stride]
        ftype = y % 5  # Exercise all 5 row filters: None, Sub, Up, Avg, Paeth
        out.append(ftype)
        for x in range(stride):
            left = row[x - colors] if x >= colors else 0
            up = prev[x]
            up_left = prev[x - colors] if x >= colors else 0
            if ftype == 0:
                pred = 0
            elif ftype == 1:
                pred = left
            elif ftype == 2:
                pred = up
            elif ftype == 3:
                pred = (left + up) >> 1
            else:
                p = left + up - up_left
                pa = abs(p - left)
                pb = abs(p - up)
                pc = abs(p - up_left)
                pred = left if (pa <= pb and pa <= pc) else (up if pb <= pc else up_left)
            out.append((row[x] - pred) & 0xFF)
        prev = row
    return bytes(out)


def build_pdf(objects: list[bytes], catalog_id: int = 1) -> bytes:
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offsets = [0]
    for idx, body in enumerate(objects, start=1):
        offsets.append(len(out))
        out.extend(f"{idx} 0 obj\n".encode("ascii"))
        out.extend(body)
        out.extend(b"\nendobj\n")
    xref_pos = len(out)
    out.extend(f"xref\n0 {len(objects) + 1}\n".encode("ascii"))
    out.extend(b"0000000000 65535 f \n")
    for off in offsets[1:]:
        out.extend(f"{off:010d} 00000 n \n".encode("ascii"))
    out.extend(
        f"trailer\n<< /Size {len(objects) + 1} /Root {catalog_id} 0 R >>\n"
        f"startxref\n{xref_pos}\n%%EOF\n".encode("ascii")
    )
    return bytes(out)


def make_stream(dict_body: str, data: bytes) -> bytes:
    return (
        f"<< {dict_body} /Length {len(data)} >>\nstream\n".encode("ascii")
        + data
        + b"\nendstream"
    )


def make_single_image_pdf(img_obj: bytes, w_pt: float = 520, h_pt: float = 160, extra_objs: list[bytes] = None) -> bytes:
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /XObject << /Im0 5 0 R >> >> /Contents 4 0 R >>",
        make_stream("", f"q\n{w_pt} 0 0 {h_pt} 36 600 cm\n/Im0 Do\nQ\n".encode("ascii")),
        img_obj,
    ]
    if extra_objs:
        objs.extend(extra_objs)
    return build_pdf(objs)


def main() -> None:
    out_dir = Path(__file__).resolve().parent

    # 1. [/FlateDecode /DCTDecode]
    jpg1 = encode_jpeg_bytes(render_text_rgb("FLATE DCT 2026"))
    (out_dir / "testPDF_edge_flate_dct.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter [/FlateDecode /DCTDecode]",
                zlib.compress(jpg1),
            )
        )
    )

    # 2. [/A85 /Fl /DCT] short names + ASCII85 partial final group
    jpg2 = encode_jpeg_bytes(render_text_rgb("A85 FL DCT SHORT"))
    flate2 = zlib.compress(jpg2)
    if len(flate2) % 4 == 0:
        flate2 += b"\x00"
    (out_dir / "testPDF_edge_a85_fl_dct_short.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter [/A85 /Fl /DCT]",
                base64.a85encode(flate2, adobe=True),
            )
        )
    )

    # 3. /RL (RunLengthDecode abbreviation, 8-bit DeviceGray)
    gray3 = render_text_rgb("RLE GRAY TEST").convert("L")
    (out_dir / "testPDF_edge_rle_gray.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /RL",
                encode_packbits_rle(gray3.tobytes()),
            )
        )
    )

    # 4. FlateDecode + Predictor 15 (PNG Optimum 10..14) + RGB
    rgb4 = render_text_rgb("PREDICTOR 15 OK")
    (out_dir / "testPDF_edge_predictor15_rgb.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode "
                "/DecodeParms << /Predictor 15 /Colors 3 /BitsPerComponent 8 /Columns 520 >>",
                zlib.compress(encode_png_predictor15(rgb4.tobytes(), 520, 3)),
            )
        )
    )

    # 5. Indexed 4-bit palette image
    raw5 = render_text_rgb("INDEXED 4BIT OK").convert("L").tobytes()
    packed5 = bytearray()
    for y in range(160):
        row = raw5[y * 520 : (y + 1) * 520]
        for x in range(0, 520, 2):
            packed5.append(((row[x] >> 4) << 4) | (row[x + 1] >> 4))
    palette = bytearray()
    for i in range(16):
        v = min(255, i * 17)
        palette.extend([v, v, v])
    (out_dir / "testPDF_edge_indexed_4bit.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                f"/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                f"/ColorSpace [/Indexed /DeviceRGB 15 <{palette.hex().upper()}>] "
                f"/BitsPerComponent 4 /Filter /FlateDecode",
                zlib.compress(bytes(packed5)),
            )
        )
    )

    # 6. DeviceCMYK + SMask alpha compositing onto white
    cmyk_fg = bytes([0, 0, 0, 255] * (520 * 160))
    smask_img = render_text_rgb("CMYK SMASK 2026").convert("L")
    alpha_bytes = bytes(255 - b for b in smask_img.tobytes())
    (out_dir / "testPDF_edge_cmyk_smask.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceCMYK /BitsPerComponent 8 /Filter /FlateDecode /SMask 6 0 R",
                zlib.compress(cmyk_fg),
            ),
            extra_objs=[
                make_stream(
                    "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                    "/ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode",
                    zlib.compress(alpha_bytes),
                )
            ],
        )
    )

    # 7a. Inline Image (/F [/A85 /DCT])
    in_jpg = encode_jpeg_bytes(render_text_rgb("INLINE BI ID EI"))
    content_stream = (
        b"q\n520 0 0 160 36 600 cm\n"
        b"BI /W 520 /H 160 /CS /RGB /BPC 8 /F [/A85 /DCT] ID\n"
        + base64.a85encode(in_jpg, adobe=True)
        + b"\nEI\nQ\n"
    )
    (out_dir / "testPDF_edge_inline_a85_dct.pdf").write_bytes(
        build_pdf(
            [
                b"<< /Type /Catalog /Pages 2 0 R >>",
                b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R >>",
                make_stream("", content_stream),
            ]
        )
    )

    # 7b. Inline uncompressed RGB with embedded " EI " collision bytes + Flate inline image
    raw_inline = bytearray(render_text_rgb("RAW EI COLLIDE").tobytes())
    raw_inline[0:12] = b"\xff\xff\xff EI \xff\xff\xff\xff\xff"
    flate_inline = zlib.compress(render_text_rgb("FLATE INLINE OK").convert("L").tobytes())
    content_stream_2 = (
        b"q\n520 0 0 160 36 600 cm\n"
        b"BI /W 520 /H 160 /CS /RGB /BPC 8 ID "
        + bytes(raw_inline)
        + b"\nEI\nQ\n"
        b"q\n520 0 0 160 36 400 cm\n"
        b"BI /W 520 /H 160 /CS /G /BPC 8 /F /Fl ID "
        + flate_inline
        + b"\nEI\nQ\n"
    )
    (out_dir / "testPDF_edge_inline_raw_and_flate.pdf").write_bytes(
        build_pdf(
            [
                b"<< /Type /Catalog /Pages 2 0 R >>",
                b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R >>",
                make_stream("", content_stream_2),
            ]
        )
    )

    # 8. Header-only text (>10 tokens at top) + full-page scan + Stamp Annotation /AP /N
    scan_jpg = encode_jpeg_bytes(render_text_rgb("HEADER SCAN KEEP", width=520, height=180))
    stamp_jpg = encode_jpeg_bytes(render_text_rgb("STAMP AP SEAL", width=480, height=140))
    header_cmds = [b"BT /F1 10 Tf "]
    for idx in range(12):
        header_cmds.append(f"1 0 0 1 {30 + idx * 42} 822 Tm (H{idx}) Tj ".encode("ascii"))
    header_cmds.append(b"ET\nq\n560 0 0 780 15 20 cm\n/Im0 Do\nQ\n")
    (out_dir / "testPDF_edge_annot_and_header_scan.pdf").write_bytes(
        build_pdf(
            [
                b"<< /Type /Catalog /Pages 2 0 R >>",
                b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                (
                    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                    b"/Resources << /Font << /F1 5 0 R >> /XObject << /Im0 6 0 R >> >> "
                    b"/Annots [7 0 R] /Contents 4 0 R >>"
                ),
                make_stream("", b"".join(header_cmds)),
                b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
                make_stream(
                    "/Type /XObject /Subtype /Image /Width 520 /Height 180 "
                    "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode",
                    scan_jpg,
                ),
                b"<< /Type /Annot /Subtype /Stamp /Rect [50 50 300 150] /AP << /N 8 0 R >> >>",
                make_stream(
                    "/Type /XObject /Subtype /Form /BBox [0 0 480 140] "
                    "/Resources << /XObject << /StImg 9 0 R >> >>",
                    b"q\n480 0 0 140 0 0 cm\n/StImg Do\nQ\n",
                ),
                make_stream(
                    "/Type /XObject /Subtype /Image /Width 480 /Height 140 "
                    "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode",
                    stamp_jpg,
                ),
            ]
        )
    )

    # 9a. Chained [/FlateDecode /JPXDecode] with real JPEG 2000 (JP2 container) OCR payload
    real_jp2 = encode_jp2_bytes(render_text_rgb("FLATE JPX 2026"), raw_codestream=False)
    (out_dir / "testPDF_edge_flate_jpx.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter [/FlateDecode /JPXDecode]",
                zlib.compress(real_jp2),
            )
        )
    )

    # 9b. Direct /Filter /JPXDecode with raw J2K codestream (FF 4F FF 51)
    real_j2k = encode_jp2_bytes(render_text_rgb("JPX J2K DIRECT"), raw_codestream=True)
    (out_dir / "testPDF_edge_jpx_direct.pdf").write_bytes(
        make_single_image_pdf(
            make_stream(
                "/Type /XObject /Subtype /Image /Width 520 /Height 160 "
                "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /JPXDecode",
                real_j2k,
            )
        )
    )

    # 10. Genuine dual-layer OCR PDF (body text >=40 non-ws chars & vertical span >= 25% of page) -> skips background
    dual_cmds = [b"BT /F1 12 Tf "]
    for idx in range(5):
        y = 700 - idx * 80
        dual_cmds.append(f"1 0 0 1 40 {y} Tm (DUALLAYERBODYLINE{idx}ABCDEFGH) Tj ".encode("ascii"))
    dual_cmds.append(b"ET\nq\n560 0 0 780 15 20 cm\n/Im0 Do\nQ\n")
    (out_dir / "testPDF_edge_dual_layer_skip.pdf").write_bytes(
        build_pdf(
            [
                b"<< /Type /Catalog /Pages 2 0 R >>",
                b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                (
                    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] "
                    b"/Resources << /Font << /F1 5 0 R >> /XObject << /Im0 6 0 R >> >> "
                    b"/Contents 4 0 R >>"
                ),
                make_stream("", b"".join(dual_cmds)),
                b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
                make_stream(
                    "/Type /XObject /Subtype /Image /Width 520 /Height 180 "
                    "/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode",
                    scan_jpg,
                ),
            ]
        )
    )

    print(f"Generated 12 synthetic PDF fixtures in {out_dir}")


if __name__ == "__main__":
    main()
