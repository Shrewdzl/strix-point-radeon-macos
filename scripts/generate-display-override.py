#!/usr/bin/env python3
import argparse
import json
import pathlib
import plistlib
import struct
import subprocess
import sys


def parse_edid_metadata(edid_bytes):
    if len(edid_bytes) < 128 or edid_bytes[:8] != b"\x00\xff\xff\xff\xff\xff\xff\x00":
        raise ValueError("invalid EDID header or length")
    raw_vendor = struct.unpack_from(">H", edid_bytes, 8)[0]
    raw_product = struct.unpack_from("<H", edid_bytes, 10)[0]
    dtd_base = 54
    pixclk_10khz = struct.unpack_from("<H", edid_bytes, dtd_base)[0]
    native_w = 0
    native_h = 0
    if pixclk_10khz != 0:
        native_w = edid_bytes[dtd_base + 2] | ((edid_bytes[dtd_base + 4] & 0xF0) << 4)
        native_h = edid_bytes[dtd_base + 5] | ((edid_bytes[dtd_base + 7] & 0xF0) << 4)
    return raw_vendor, raw_product, native_w, native_h


def detect_native_resolution():
    try:
        proc = subprocess.run(
            ["/usr/sbin/system_profiler", "SPDisplaysDataType", "-json"],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            timeout=5,
            check=False,
        )
        if proc.returncode == 0 and proc.stdout:
            payload = json.loads(proc.stdout)
            for gpu_item in payload.get("SPDisplaysDataType", []):
                for disp_item in gpu_item.get("spdisplays_ndrvs", []):
                    pixel_str = disp_item.get("_spdisplays_pixels", "")
                    parts = pixel_str.lower().replace(" ", "").split("x")
                    if len(parts) == 2 and parts[0].isdigit() and parts[1].isdigit():
                        return int(parts[0]), int(parts[1])
    except Exception:
        pass
    return 2560, 1600


def encode_scale_entries(width_px, height_px, include_hidpi):
    entries = [struct.pack(">III", width_px, height_px, 0x00000001)]
    if include_hidpi:
        entries.append(struct.pack(">IIII", width_px, height_px, 0x00000001, 0x00200000))
    return entries


def build_resolution_list(native_w, native_h, scale_factors, custom_modes):
    seen_pairs = set()
    ordered_pairs = []
    for scale_val in scale_factors:
        if scale_val <= 0:
            continue
        scaled_w = int(round(native_w / scale_val))
        scaled_h = int(round(native_h / scale_val))
        scaled_w = max(640, scaled_w - (scaled_w % 2))
        scaled_h = max(480, scaled_h - (scaled_h % 2))
        pair = (scaled_w, scaled_h)
        if pair not in seen_pairs:
            seen_pairs.add(pair)
            ordered_pairs.append(pair)
    for mode_spec in custom_modes:
        cleaned = mode_spec.strip().lower()
        if not cleaned or "x" not in cleaned:
            continue
        w_text, h_text = cleaned.split("x", 1)
        pair = (int(w_text), int(h_text))
        if pair not in seen_pairs:
            seen_pairs.add(pair)
            ordered_pairs.append(pair)
    ordered_pairs.sort(key=lambda item: (item[0], item[1]), reverse=True)
    raw_entries = []
    for width_px, height_px in ordered_pairs:
        raw_entries.extend(encode_scale_entries(width_px, height_px, True))
    return raw_entries


def parse_int_auto(raw_text):
    return int(raw_text, 0)


def main():
    parser = argparse.ArgumentParser(description="Generate macOS Display Override plist")
    parser.add_argument("--width", type=int, default=0)
    parser.add_argument("--height", type=int, default=0)
    parser.add_argument("--scales", default="1.0,1.25,1.5,1.75,2.0")
    parser.add_argument("--custom-modes", default="")
    parser.add_argument("--vendor-id", type=parse_int_auto, default=0x756E6B6E)
    parser.add_argument("--product-id", type=parse_int_auto, default=0x0717)
    parser.add_argument("--name", default="AMD Radeon Internal Display")
    parser.add_argument("--edid", default="")
    parser.add_argument("--peak-nits", type=float, default=0.0)
    parser.add_argument("--sdr-nits", type=float, default=0.0)
    parser.add_argument("--output", default="-")
    args = parser.parse_args()

    edid_bytes = b""
    edid_w = 0
    edid_h = 0
    vendor_id = args.vendor_id
    product_id = args.product_id
    if args.edid:
        edid_bytes = pathlib.Path(args.edid).read_bytes()
        _raw_v, _raw_p, edid_w, edid_h = parse_edid_metadata(edid_bytes)

    native_w = args.width
    native_h = args.height
    if native_w <= 0 or native_h <= 0:
        if edid_w > 0 and edid_h > 0:
            native_w, native_h = edid_w, edid_h
        else:
            native_w, native_h = detect_native_resolution()

    scale_factors = [float(item.strip()) for item in args.scales.split(",") if item.strip()]
    custom_modes = [item.strip() for item in args.custom_modes.split(",") if item.strip()]

    plist_dict = {
        "DisplayProductID": int(product_id),
        "DisplayVendorID": int(vendor_id),
        "DisplayProductName": str(args.name),
        "IOGFlags": 4,
        "scale-resolutions": build_resolution_list(native_w, native_h, scale_factors, custom_modes),
    }
    if edid_bytes:
        plist_dict["IODisplayEDID"] = edid_bytes
    if args.peak_nits > 0.0:
        plist_dict["display-peak-luminance-limit"] = float(args.peak_nits)
    if args.sdr_nits > 0.0:
        plist_dict["display-sdr-luminance-limit"] = float(args.sdr_nits)

    encoded_xml = plistlib.dumps(plist_dict, fmt=plistlib.FMT_XML, sort_keys=True)
    if args.output == "-":
        sys.stdout.buffer.write(encoded_xml)
    else:
        out_path = pathlib.Path(args.output)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_bytes(encoded_xml)
        print(f"wrote {out_path} ({native_w}x{native_h})")


if __name__ == "__main__":
    main()
