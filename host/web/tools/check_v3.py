#!/usr/bin/env python3
"""
Visual Pass 3 objective check & comparison composite builder (host/web/tools/check_v3.py).
  - Measures relative luminance > 0.95 pixel fraction across all 8 v3_<phase>.png shots (< 1.50% required).
  - Builds host/web/shots/v3_compare.png comparing Visual Pass 2 (v2) | Visual Pass 3 (v3) | Reference & highlights.
"""

from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]  # host/web
SHOTS = ROOT / "shots"
REF = ROOT.parents[1] / "docs" / "visual" / "reference_cockpit.png"

PHASES = [
    "v3_normal.png",
    "v3_twin_crash_split.png",
    "v3_ask1.png",
    "v3_ask2.png",
    "v3_rmf_hold.png",
    "v3_rmf_blocked.png",
    "v3_rmf_lane_change.png",
    "v3_rmf_stopped.png",
]


def luminance_over_95(path: Path):
    arr = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0
    lum = 0.2126 * arr[:, :, 0] + 0.7152 * arr[:, :, 1] + 0.0722 * arr[:, :, 2]
    over = int((lum > 0.95).sum())
    total = int(lum.size)
    return (over / total) * 100.0, over, total


def load_font(size: int):
    for p in (
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    ):
        if Path(p).exists():
            return ImageFont.truetype(p, size)
    return ImageFont.load_default()


def build_composite():
    # 3 columns (v2 | v3 | reference / v3 highlights) x 4 rows
    rows = [
        (
            ("v2 · RMF_HOLD BLOCKED", SHOTS / "v2_rmf_blocked.png"),
            ("v3 · RMF_HOLD BLOCKED", SHOTS / "v3_rmf_blocked.png"),
            ("REFERENCE TARGET", REF),
        ),
        (
            ("v2 · NORMAL (LOW CHASE)", SHOTS / "v2_normal.png"),
            ("v3 · NORMAL (STATIC WORLD + SKY)", SHOTS / "v3_normal.png"),
            ("v3 · SPLIT HOOK (TWIN CRASH)", SHOTS / "v3_twin_crash_split.png"),
        ),
        (
            ("v2 · ASK1 (FACING HEADLIGHTS)", SHOTS / "v2_ask1.png"),
            ("v3 · ASK1 (FACING HEADLIGHTS)", SHOTS / "v3_ask1.png"),
            ("v3 · RMF_HOLD (GANTRY + ROAD)", SHOTS / "v3_rmf_hold.png"),
        ),
        (
            ("v2 · RMF_LANE_CHANGE", SHOTS / "v2_rmf_lane_change.png"),
            ("v3 · RMF_LANE_CHANGE", SHOTS / "v3_rmf_lane_change.png"),
            ("v3 · RMF_STOPPED (CONTOURED TAIL)", SHOTS / "v3_rmf_stopped.png"),
        ),
    ]

    cell_w, cell_h = 640, 360
    pad = 14
    header_h = 40
    label_h = 26
    cols = 3
    n_rows = len(rows)

    canvas_w = pad + cols * (cell_w + pad)
    canvas_h = header_h + pad + n_rows * (cell_h + label_h + pad)

    comp = Image.new("RGB", (canvas_w, canvas_h), (8, 12, 20))
    draw = ImageDraw.Draw(comp)
    f_hdr = load_font(16)
    f_lbl = load_font(13)

    col_headers = [
        ("VISUAL PASS 2 (v2)", (148, 172, 196)),
        ("VISUAL PASS 3 (v3)", (68, 224, 245)),
        ("REFERENCE / v3 HIGHLIGHTS", (240, 178, 72)),
    ]
    for ci, (title, col) in enumerate(col_headers):
        x = pad + ci * (cell_w + pad)
        draw.text((x + 6, 12), title, fill=col, font=f_hdr)

    for ri, row in enumerate(rows):
        y = header_h + pad + ri * (cell_h + label_h + pad)
        for ci, (label, path) in enumerate(row):
            x = pad + ci * (cell_w + pad)
            if path.exists():
                im = Image.open(path).convert("RGB").resize((cell_w, cell_h), Image.Resampling.LANCZOS)
                comp.paste(im, (x, y))
            else:
                draw.rectangle([x, y, x + cell_w, y + cell_h], fill=(22, 16, 20), outline=(120, 40, 40))
            draw.rectangle([x, y, x + cell_w - 1, y + cell_h - 1], outline=(38, 52, 72))
            draw.text((x + 4, y + cell_h + 5), label, fill=(208, 222, 238), font=f_lbl)

    out_path = SHOTS / "v3_compare.png"
    comp.save(out_path, optimize=True)
    print(f"\nSaved comparison composite -> {out_path} ({canvas_w}x{canvas_h})")


def main():
    print("=== VISUAL PASS 3 LUMINANCE CHECK (lum > 0.95 < 1.50%) ===")
    worst = 0.0
    all_ok = True
    missing = []
    for name in PHASES:
        p = SHOTS / name
        if not p.exists():
            missing.append(name)
            all_ok = False
            continue
        pct, over, total = luminance_over_95(p)
        worst = max(worst, pct)
        status = "PASS" if pct < 1.50 else "FAIL"
        if pct >= 1.50:
            all_ok = False
        print(f"  [{status}] {name:<26s} lum>0.95 = {pct:.3f}% ({over}/{total} px)")

    if missing:
        print(f"  MISSING: {', '.join(missing)}")
    else:
        print(f"  Worst across all 8 phases: {worst:.3f}% (limit < 1.500%) -> {'ALL PASS' if all_ok else 'FAIL'}")

    build_composite()


if __name__ == "__main__":
    main()
