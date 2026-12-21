#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""
Generate src/waze_font_data.hpp with compact 16x16 normalized glyph templates
and baseline/cap-height geometry metrics for cphud-waze banner OCR.

Usage:
  python tools/gen_waze_templates.py
  python tools/gen_waze_templates.py --font /path/to/SF-Pro.ttf --weight 700
"""

import argparse
import math
import os
import subprocess
import sys
import tempfile
from PIL import Image, ImageDraw, ImageFont

DIST_CHARS = "0123456789.,mkftydin"
STREET_CHARS = (
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789"
    "ČĆĐŠŽčćđšž"
    ".-/()"
)

GRID = 16


def find_default_font():
    # Prefer open-source Inter-Bold (SIL OFL, SF Pro metric/glyph twin with footless '1'
    # and full Serbian diacritics), then Roboto-Bold, then DejaVuSans-Bold.
    candidates = [
        "/usr/share/fonts/opentype/inter/Inter-Bold.otf",
        "/usr/share/fonts/truetype/roboto/unhinted/RobotoTTF/Roboto-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    ]
    for p in candidates:
        if os.path.isfile(p):
            return p, None
    # On Windows with WSL2 Ubuntu, extract open-source Inter-Bold / Roboto-Bold / DejaVuSans-Bold
    if os.name == "nt":
        for wsl_font in candidates:
            try:
                data = subprocess.check_output(
                    ["wsl", "-d", "Ubuntu-24.04", "-u", "root", "--", "cat", wsl_font],
                    stderr=subprocess.DEVNULL,
                )
                if len(data) > 10000:
                    base = os.path.basename(wsl_font)
                    fd, tmp = tempfile.mkstemp(suffix="_" + base)
                    os.write(fd, data)
                    os.close(fd)
                    return tmp, f"{base} (WSL)"
            except Exception:
                pass
    for p in [r"C:\Windows\Fonts\segoeuib.ttf", r"C:\Windows\Fonts\arialbd.ttf"]:
        if os.path.isfile(p):
            return p, None
    raise RuntimeError("No suitable sans-serif bold font found; pass --font <path.ttf>")


def render_charset(font_path, chars, size=64, weight=None):
    font = ImageFont.truetype(font_path, size)
    if weight is not None:
        try:
            font.set_variation_by_axes([100, weight])
        except Exception:
            try:
                font.set_variation_by_axes([weight])
            except Exception:
                pass

    # Reference cap-height metrics from 'H'
    ref = Image.new("L", (160, 160), 0)
    ImageDraw.Draw(ref).text((20, 20), "H", fill=255, font=font)
    rbb = ref.getbbox()
    if not rbb:
        raise RuntimeError("Failed to render reference glyph 'H'")
    cap_top, cap_bot = rbb[1], rbb[3]
    cap_h = float(cap_bot - cap_top)

    entries = []
    for ch in chars:
        img = Image.new("L", (160, 160), 0)
        ImageDraw.Draw(img).text((20, 20), ch, fill=255, font=font)
        bb = img.getbbox()
        if not bb:
            continue
        crop = img.crop(bb).resize((GRID, GRID), Image.Resampling.BILINEAR)
        if hasattr(crop, "get_flattened_data"):
            raw = list(crop.get_flattened_data())
        else:
            raw = list(crop.getdata())
        arr = [p / 255.0 for p in raw]
        mean = sum(arr) / len(arr)
        arr = [v - mean for v in arr]
        norm = math.sqrt(sum(v * v for v in arr))
        if norm < 1e-6:
            norm = 1.0
        # Store unit vector scaled by 1024 as int16? Wait: max value of unit vector in R^256
        # is <= 1.0 (typically <= 0.25), so scaling by 512 fits easily in int16 with high precision,
        # or scaling by 256 fits in int8 [-127..127] (since max |v/norm| <= 0.45 -> 0.45*256=115)!
        # Let's check max abs and clamp safely to [-127, 127] with scale = 256.0.
        q = [max(-127, min(127, int(round((v / norm) * 256.0)))) for v in arr]
        # Re-compute exact integer norm so C++ dot product uses exact normalization!
        qnorm = math.sqrt(sum(x * x for x in q))
        aspect = (bb[2] - bb[0]) / max(1.0, float(bb[3] - bb[1]))
        h_rel = (bb[3] - bb[1]) / cap_h
        top_rel = (bb[1] - cap_top) / cap_h
        bot_rel = (bb[3] - cap_bot) / cap_h
        entries.append((ch, q, qnorm, aspect, h_rel, top_rel, bot_rel))
    return entries


def c_escape_utf8(ch):
    b = ch.encode("utf-8")
    out = []
    for byte in b:
        if byte == ord("\\"):
            out.append("\\\\")
        elif byte == ord('"'):
            out.append('\\"')
        elif 32 <= byte < 127:
            out.append(chr(byte))
        else:
            out.append(f"\\x{byte:02x}")
    return '"' + "".join(out) + '"'


def emit_table(lines, name, entries):
    lines.append(f"static const int k{name}Count = {len(entries)};")
    lines.append(f"static const GlyphTemplate k{name}Templates[{len(entries)}] = {{")
    for ch, q, qnorm, aspect, h_rel, top_rel, bot_rel in entries:
        vec_str = ",".join(str(x) for x in q)
        lines.append(
            f"    {{ {c_escape_utf8(ch)}, {qnorm:.4f}f, {aspect:.4f}f, "
            f"{h_rel:.4f}f, {top_rel:.4f}f, {bot_rel:.4f}f, {{ {vec_str} }} }},"
        )
    lines.append("};")
    lines.append("")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--font", help="Path to TTF/OTF font (default: open-source DejaVuSans-Bold)")
    ap.add_argument("--weight", type=int, default=None, help="Optional variable-font weight (e.g. 700)")
    ap.add_argument(
        "--out",
        default=os.path.join(os.path.dirname(__file__), "..", "src", "waze_font_data.hpp"),
        help="Output header path",
    )
    args = ap.parse_args()

    tmp_to_remove = None
    if args.font:
        font_path = args.font
        font_label = os.path.basename(font_path)
    else:
        font_path, label = find_default_font()
        font_label = label or os.path.basename(font_path)
        if label and "(WSL)" in label:
            tmp_to_remove = font_path

    try:
        dist_entries = render_charset(font_path, DIST_CHARS, size=64, weight=args.weight)
        str_entries = render_charset(font_path, STREET_CHARS, size=64, weight=args.weight)
    finally:
        if tmp_to_remove and os.path.exists(tmp_to_remove):
            os.unlink(tmp_to_remove)

    lines = [
        "// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0",
        f"// Auto-generated by tools/gen_waze_templates.py from {font_label}.",
        "// 16x16 zero-mean normalized glyph templates + vertical geometry for Waze banner OCR.",
        "#ifndef CP_WAZE_FONT_DATA_HPP",
        "#define CP_WAZE_FONT_DATA_HPP",
        "",
        "#include <stdint.h>",
        "",
        "namespace cp {",
        "namespace waze {",
        "",
        "static const int kGlyphGrid = 16;",
        "static const int kGlyphPixels = 256;",
        "",
        "struct GlyphTemplate {",
        "    const char* utf8;",
        "    float norm;",
        "    float aspect;",
        "    float h_rel;",
        "    float top_rel;",
        "    float bot_rel;",
        "    int8_t vec[256];",
        "};",
        "",
    ]
    emit_table(lines, "Dist", dist_entries)
    emit_table(lines, "Street", str_entries)
    lines.extend([
        "} // namespace waze",
        "} // namespace cp",
        "",
        "#endif",
        "",
    ])

    out_path = os.path.abspath(args.out)
    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines))
    print(f"Generated {out_path} ({len(dist_entries)} dist + {len(str_entries)} street glyphs from {font_label})")


if __name__ == "__main__":
    main()
