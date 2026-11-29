#!/bin/bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_HEADER="${1:-${SCRIPT_DIR}/vcn_settle_payload.h}"
FFMPEG_PREFIX="${FFMPEG_PREFIX:-/Users/Shared/gpu/ffmpeg}"
FFMPEG_BIN="${FFMPEG_BIN:-${FFMPEG_PREFIX}/bin/ffmpeg}"
if [ ! -x "${FFMPEG_BIN}" ]; then
    FFMPEG_BIN="$(command -v ffmpeg || true)"
fi
if [ -z "${FFMPEG_BIN}" ] || [ ! -x "${FFMPEG_BIN}" ]; then
    echo "ERROR: ffmpeg not found; set FFMPEG_BIN or FFMPEG_PREFIX" >&2
    exit 1
fi

TMP_MP4="${TMPDIR:-/tmp}/vcn_settle_color.$$.mp4"
cleanup_tmp() {
    if [ -e "${TMP_MP4}" ]; then
        mkdir -p "${HOME}/.Trash"
        mv -f "${TMP_MP4}" "${HOME}/.Trash/vcn_settle_color.$$.mp4" 2>/dev/null || true
    fi
}
trap cleanup_tmp EXIT

if "${FFMPEG_BIN}" -hide_banner -encoders 2>/dev/null | grep -q 'libx264'; then
    "${FFMPEG_BIN}" -hide_banner -loglevel error -y \
        -f lavfi -i color=c=0x102030:s=1920x1080:r=30:d=0.5 \
        -frames:v 15 -c:v libx264 -pix_fmt yuv420p -g 15 -bf 0 -movflags +faststart \
        "${TMP_MP4}"
else
    "${FFMPEG_BIN}" -hide_banner -loglevel error -y \
        -f lavfi -i color=c=0x102030:s=1920x1080:r=30:d=0.5 \
        -frames:v 15 -c:v h264_videotoolbox -allow_sw 1 -pix_fmt yuv420p -b:v 2000k -g 15 -movflags +faststart \
        "${TMP_MP4}"
fi

python3 - "${TMP_MP4}" "${OUT_HEADER}" <<'PYEOF'
import pathlib
import struct
import sys

mp4_bytes = pathlib.Path(sys.argv[1]).read_bytes()
out_path = pathlib.Path(sys.argv[2])

def iter_boxes(buf, start_off, end_off):
    cursor = start_off
    while cursor + 8 <= end_off:
        box_size, box_type = struct.unpack_from(">I4s", buf, cursor)
        hdr_len = 8
        if box_size == 1:
            box_size = struct.unpack_from(">Q", buf, cursor + 8)[0]
            hdr_len = 16
        elif box_size == 0:
            box_size = end_off - cursor
        if box_size < hdr_len or cursor + box_size > end_off:
            break
        yield box_type, cursor + hdr_len, cursor + box_size
        cursor += box_size

def find_box(buf, start_off, end_off, target_type):
    for box_type, body_start, body_end in iter_boxes(buf, start_off, end_off):
        if box_type == target_type:
            return body_start, body_end
    return None

moov = find_box(mp4_bytes, 0, len(mp4_bytes), b"moov")
if moov is None:
    raise SystemExit("missing moov box")
trak = find_box(mp4_bytes, moov[0], moov[1], b"trak")
mdia = find_box(mp4_bytes, trak[0], trak[1], b"mdia")
mdhd = find_box(mp4_bytes, mdia[0], mdia[1], b"mdhd")
mdhd_ver = mp4_bytes[mdhd[0]]
timescale = struct.unpack_from(">I", mp4_bytes, mdhd[0] + (20 if mdhd_ver == 1 else 12))[0]
minf = find_box(mp4_bytes, mdia[0], mdia[1], b"minf")
stbl = find_box(mp4_bytes, minf[0], minf[1], b"stbl")

stsd = find_box(mp4_bytes, stbl[0], stbl[1], b"stsd")
avc1 = find_box(mp4_bytes, stsd[0] + 8, stsd[1], b"avc1")
avcc = find_box(mp4_bytes, avc1[0] + 78, avc1[1], b"avcC")
avcc_bytes = mp4_bytes[avcc[0]:avcc[1]]

stts = find_box(mp4_bytes, stbl[0], stbl[1], b"stts")
frame_dur = struct.unpack_from(">I", mp4_bytes, stts[0] + 12)[0]

stsz = find_box(mp4_bytes, stbl[0], stbl[1], b"stsz")
default_sz, sample_cnt = struct.unpack_from(">II", mp4_bytes, stsz[0] + 4)
if default_sz != 0:
    sample_sizes = [default_sz] * sample_cnt
else:
    sample_sizes = list(struct.unpack_from(f">{sample_cnt}I", mp4_bytes, stsz[0] + 12))

stco = find_box(mp4_bytes, stbl[0], stbl[1], b"stco")
if stco is not None:
    chunk_cnt = struct.unpack_from(">I", mp4_bytes, stco[0] + 4)[0]
    chunk_offs = list(struct.unpack_from(f">{chunk_cnt}I", mp4_bytes, stco[0] + 8))
else:
    co64 = find_box(mp4_bytes, stbl[0], stbl[1], b"co64")
    chunk_cnt = struct.unpack_from(">I", mp4_bytes, co64[0] + 4)[0]
    chunk_offs = list(struct.unpack_from(f">{chunk_cnt}Q", mp4_bytes, co64[0] + 8))

stsc = find_box(mp4_bytes, stbl[0], stbl[1], b"stsc")
stsc_cnt = struct.unpack_from(">I", mp4_bytes, stsc[0] + 4)[0]
stsc_entries = [
    struct.unpack_from(">III", mp4_bytes, stsc[0] + 8 + idx * 12)
    for idx in range(stsc_cnt)
]

frames = []
sample_idx = 0
for chunk_idx, chunk_off in enumerate(chunk_offs):
    chunk_num = chunk_idx + 1
    samples_in_chunk = stsc_entries[0][1]
    for first_chunk, per_chunk, _desc in stsc_entries:
        if chunk_num >= first_chunk:
            samples_in_chunk = per_chunk
    cur_off = chunk_off
    for _slot in range(samples_in_chunk):
        if sample_idx >= len(sample_sizes):
            break
        sz = sample_sizes[sample_idx]
        frames.append(mp4_bytes[cur_off:cur_off + sz])
        cur_off += sz
        sample_idx += 1

def format_bytes(data_buf):
    lines = []
    for pos in range(0, len(data_buf), 16):
        chunk = data_buf[pos:pos + 16]
        lines.append("    " + ", ".join(f"0x{val:02x}" for val in chunk) + ",")
    return "\n".join(lines)

out_lines = [
    "#ifndef VCN_SETTLE_PAYLOAD_H",
    "#define VCN_SETTLE_PAYLOAD_H",
    "",
    "#include <stddef.h>",
    "#include <stdint.h>",
    "",
    "static const int32_t kVcnSettleWidth = 1920;",
    "static const int32_t kVcnSettleHeight = 1080;",
    f"static const int32_t kVcnSettleTimescale = {timescale};",
    f"static const int64_t kVcnSettleFrameDuration = {frame_dur};",
    f"static const size_t kVcnSettleFrameCount = {len(frames)};",
    "",
    "static const uint8_t kVcnSettleAvccBytes[] = {",
    format_bytes(avcc_bytes),
    "};",
    "static const size_t kVcnSettleAvccSize = sizeof(kVcnSettleAvccBytes);",
    "",
]

for frame_idx, frame_buf in enumerate(frames):
    out_lines.append(f"static const uint8_t kVcnSettleFrame{frame_idx}Bytes[] = {{")
    out_lines.append(format_bytes(frame_buf))
    out_lines.append("};")
    out_lines.append("")

out_lines.append("static const uint8_t *const kVcnSettleFrames[] = {")
for frame_idx in range(len(frames)):
    out_lines.append(f"    kVcnSettleFrame{frame_idx}Bytes,")
out_lines.append("};")
out_lines.append("")
out_lines.append("static const size_t kVcnSettleFrameSizes[] = {")
for frame_idx in range(len(frames)):
    out_lines.append(f"    sizeof(kVcnSettleFrame{frame_idx}Bytes),")
out_lines.append("};")
out_lines.append("")
out_lines.append("#endif")
out_path.write_text("\n".join(out_lines) + "\n", encoding="utf-8")
PYEOF
echo "generated ${OUT_HEADER}"
