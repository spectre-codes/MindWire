"""
MINDWIRE Track C — Visual Pass 2 Objective Checks & Composite Generator
Run: python3 host/web/tools/check_v2.py

Checks:
  1. Luminance > 0.95 pixel fraction (< 1.5% required) across all v2_*.png phase shots.
  2. Builds side-by-side comparison composite: host/web/shots/v2_compare.png
     (Earlier Phase Shots vs Visual Pass 2 vs docs/visual/reference_cockpit.png).
"""

import os
import sys
from PIL import Image, ImageDraw, ImageFont

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
WEB_DIR = os.path.dirname(SCRIPT_DIR)
SHOTS_DIR = os.path.join(WEB_DIR, "shots")
REPO_ROOT = os.path.dirname(os.path.dirname(WEB_DIR))
REF_PATH = os.path.join(REPO_ROOT, "docs", "visual", "reference_cockpit.png")

PHASES = [
    ("normal", "phase_01_normal.png", "v2_normal.png"),
    ("twin_crash_split", "phase_02_twin_crash_split.png", "v2_twin_crash_split.png"),
    ("ask1", "phase_03_ask1.png", "v2_ask1.png"),
    ("ask2", "phase_04_ask2.png", "v2_ask2.png"),
    ("rmf_hold", "phase_05_rmf_hold.png", "v2_rmf_hold.png"),
    ("rmf_blocked", "phase_06_rmf_blocked.png", "v2_rmf_blocked.png"),
    ("rmf_lane_change", "phase_07_rmf_lane_change.png", "v2_rmf_lane_change.png"),
    ("rmf_stopped", "phase_08_rmf_stopped.png", "v2_rmf_stopped.png"),
]


def measure_luminance_over_95(path):
    img = Image.open(path).convert("RGB")
    px = img.tobytes()
    total = img.width * img.height
    over = 0
    # sRGB relative luminance Y = (0.2126 R + 0.7152 G + 0.0722 B) / 255
    # Threshold 0.95 * 255 = 242.25
    thresh = 242.25
    for i in range(0, len(px), 3):
        y = 0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2]
        if y > thresh:
            over += 1
    pct = (over * 100.0) / max(1, total)
    return pct, over, total


def load_font(size=20):
    for p in (
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
    ):
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except Exception:
                pass
    return ImageFont.load_default()


def build_composite(out_path):
    # 4 representative rows (ASK1 facing headlights, RMF_BLOCKED matching reference, RMF_LANE_CHANGE, RMF_STOPPED)
    # 3 columns: Earlier v1 | Visual Pass 2 (v2) | Reference Mood Board / Normals
    cell_w, cell_h = 640, 360
    pad = 14
    header_h = 46
    label_h = 26

    rows = [
        ("RMF_HOLD · BLOCKED", "phase_06_rmf_blocked.png", "v2_rmf_blocked.png", REF_PATH, "REFERENCE"),
        ("ASK1 (FACING HEADLIGHTS)", "phase_03_ask1.png", "v2_ask1.png", os.path.join(SHOTS_DIR, "v2_twin_crash_split.png"), "v2 SPLIT HOOK"),
        ("RMF_LANE_CHANGE", "phase_07_rmf_lane_change.png", "v2_rmf_lane_change.png", os.path.join(SHOTS_DIR, "v2_normal.png"), "v2 NORMAL"),
        ("RMF_STOPPED (CLOSE-UP)", "phase_08_rmf_stopped.png", "v2_rmf_stopped.png", os.path.join(SHOTS_DIR, "v2_debug_normals.png"), "v2 NORMALS DEBUG"),
    ]

    total_w = pad * 4 + cell_w * 3
    total_h = header_h + pad + len(rows) * (cell_h + label_h + pad)
    canvas = Image.new("RGB", (total_w, total_h), (8, 13, 22))
    draw = ImageDraw.Draw(canvas)
    font_h = load_font(22)
    font_s = load_font(15)

    draw.text((pad, 12), "EARLIER (v1)", fill=(165, 185, 210), font=font_h)
    draw.text((pad * 2 + cell_w, 12), "VISUAL PASS 2 (v2)", fill=(45, 226, 247), font=font_h)
    draw.text((pad * 3 + cell_w * 2, 12), "REFERENCE / HIGHLIGHTS / NORMALS", fill=(245, 185, 72), font=font_h)

    for r_idx, (title, v1_name, v2_name, col3_path, col3_label) in enumerate(rows):
        y0 = header_h + pad + r_idx * (cell_h + label_h + pad)
        cols = [
            (os.path.join(SHOTS_DIR, v1_name), f"v1 · {title}"),
            (os.path.join(SHOTS_DIR, v2_name), f"v2 · {title}"),
            (col3_path, col3_label),
        ]
        for c_idx, (img_path, lbl) in enumerate(cols):
            x0 = pad + c_idx * (cell_w + pad)
            if os.path.exists(img_path):
                im = Image.open(img_path).convert("RGB").resize((cell_w, cell_h), Image.Resampling.LANCZOS)
                canvas.paste(im, (x0, y0))
            else:
                draw.rectangle([x0, y0, x0 + cell_w, y0 + cell_h], fill=(20, 26, 36))
            draw.rectangle([x0, y0 + cell_h, x0 + cell_w, y0 + cell_h + label_h], fill=(13, 20, 32))
            draw.text((x0 + 8, y0 + cell_h + 5), lbl, fill=(215, 232, 248), font=font_s)

    canvas.save(out_path, optimize=True)
    print(f"\nSaved comparison composite -> {out_path} ({total_w}x{total_h})")


def main():
    print("=== CHECK 1: Luminance > 0.95 Pixel Fraction (target < 1.50%) ===")
    all_pass = True
    worst_pct = 0.0
    for phase, _, v2_name in PHASES:
        p = os.path.join(SHOTS_DIR, v2_name)
        if not os.path.exists(p):
            print(f"  [MISSING] {v2_name}")
            all_pass = False
            continue
        pct, over, total = measure_luminance_over_95(p)
        worst_pct = max(worst_pct, pct)
        ok = pct < 1.5
        if not ok:
            all_pass = False
        status = "PASS" if ok else "FAIL"
        print(f"  [{status}] {v2_name:<26} lum>0.95 = {pct:5.3f}% ({over}/{total} px)")

    print(f"  Worst across all 8 phases: {worst_pct:.3f}% (limit < 1.500%) -> {'ALL PASS' if all_pass else 'NEEDS FIX'}")
    build_composite(os.path.join(SHOTS_DIR, "v2_compare.png"))
    return 0 if all_pass else 1


if __name__ == "__main__":
    sys.exit(main())
