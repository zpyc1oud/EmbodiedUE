from __future__ import annotations

import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw


def _probe_duration_s(video_path: Path) -> float:
    ffprobe = shutil.which("ffprobe")
    if ffprobe is None:
        ffmpeg = shutil.which("ffmpeg")
        if ffmpeg:
            for name in ("ffprobe", "ffprobe.exe"):
                candidate = Path(ffmpeg).with_name(name)
                if candidate.is_file():
                    ffprobe = str(candidate)
                    break
    if ffprobe is None:
        return 0.0
    out = subprocess.check_output(
        [
            ffprobe,
            "-v",
            "error",
            "-show_entries",
            "format=duration",
            "-of",
            "default=noprint_wrappers=1:nokey=1",
            str(video_path),
        ],
        text=True,
    ).strip()
    return float(out) if out else 0.0


def build_contact_sheet(
    video_path: Path,
    output_path: Path,
    *,
    cols: int = 3,
    rows: int = 2,
    tile_width: int = 640,
    tile_height: int = 360,
) -> Path:
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        raise RuntimeError("ffmpeg executable not found on PATH")
    if not video_path.is_file():
        raise FileNotFoundError(f"Video not found: {video_path}")

    total_frames = cols * rows
    duration_s = _probe_duration_s(video_path)

    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        timestamps: list[float] = []
        frame_files: list[Path] = []
        has_duration = duration_s > 0.1
        if has_duration:
            for idx in range(total_frames):
                frac = (idx + 0.5) / float(total_frames)
                t = round(duration_s * frac, 3)
                timestamps.append(t)
                frame_file = tmp_dir / f"frame_{idx:02d}.png"
                subprocess.run(
                    [
                        ffmpeg,
                        "-y",
                        "-loglevel",
                        "error",
                        "-ss",
                        f"{t:.3f}",
                        "-i",
                        str(video_path),
                        "-frames:v",
                        "1",
                        "-vf",
                        f"scale={tile_width}:{tile_height}",
                        str(frame_file),
                    ],
                    check=True,
                )
                frame_files.append(frame_file)
        else:
            subprocess.run(
                [
                    ffmpeg,
                    "-y",
                    "-loglevel",
                    "error",
                    "-i",
                    str(video_path),
                    "-vf",
                    f"scale={tile_width}:{tile_height}",
                    str(tmp_dir / "raw_%04d.png"),
                ],
                check=True,
            )
            raw_files = sorted(tmp_dir.glob("raw_*.png"))
            if not raw_files:
                raise RuntimeError(f"ffmpeg extracted zero frames from {video_path}")
            for idx in range(total_frames):
                src_idx = min(len(raw_files) - 1, int((idx + 0.5) * len(raw_files) / total_frames))
                frame_files.append(raw_files[src_idx])
                timestamps.append(float(src_idx + 1))

        pad = 12
        sheet_w = cols * tile_width + (cols + 1) * pad
        sheet_h = rows * tile_height + (rows + 1) * pad
        canvas = Image.new("RGB", (sheet_w, sheet_h), (18, 22, 28))
        draw = ImageDraw.Draw(canvas)

        for idx, frame_file in enumerate(frame_files):
            if not frame_file.is_file():
                continue
            with Image.open(frame_file) as opened:
                tile = opened.convert("RGB")
            col = idx % cols
            row = idx // cols
            x = pad + col * (tile_width + pad)
            y = pad + row * (tile_height + pad)
            canvas.paste(tile, (x, y))
            label = f"#{idx + 1} t={timestamps[idx]:.2f}s" if has_duration else f"#{int(timestamps[idx])}"
            draw.rectangle([x + 6, y + 6, x + 150, y + 30], fill=(12, 16, 22))
            draw.text((x + 12, y + 11), label, fill=(245, 225, 140))

        output_path.parent.mkdir(parents=True, exist_ok=True)
        canvas.save(output_path)
    return output_path


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Create a contact sheet from an MP4 clip.")
    parser.add_argument("video", type=Path, help="Input MP4 path.")
    parser.add_argument("output", type=Path, help="Output PNG path.")
    parser.add_argument("--cols", type=int, default=3)
    parser.add_argument("--rows", type=int, default=2)
    args = parser.parse_args(argv)
    out = build_contact_sheet(args.video, args.output, cols=args.cols, rows=args.rows)
    print(f"[PASS] Contact sheet written -> {out} ({out.stat().st_size} bytes)")
    return 0
