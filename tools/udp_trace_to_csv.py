#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""将 KPT ADC 逐包追踪 sidecar 转成 CSV / 汇总。

输入:
    <run_dir>/packets.bin   64 B 文件头 + N×128 B 记录 (小端, 布局见下)
    <run_dir>/blocks.csv    block_id,file_name,bytes,adc_packets,emitted,queued,written,error
    <run_dir>/summary.txt

输出:
    <run_dir>/packets.csv   文档 4.3 要求的逐包字段

记录布局 (128 B, little-endian), 与 udp_capture_diag.cpp::encodeRecord 一致:
    0   u32 magic 'KTR1'      4  u16 version
    6   u8  type              7  u8  status
    8   u16 stage_bits        10 u16 channel_mask
    12  u32 capture_id        16 u32 config_seq
    20  u32 fragment_number   24 u32 fragment_total
    28  u64 frame_number      36 u64 display_seq
    44  u32 frame_offset      48 u32 packet_count
    52  u32 datagram_bytes    56 u64 first_raw_index
    64  u32 source_ip         68 u32 arrival_order
    72  u64 rx_us             80 u64 block_id
    88  u64 block_offset      96 u32 flags
    100 u32 error_code        104..119 保留 (16 B)
    120 u32 rate_khz          124..127 保留 (4 B)

用法:
    python udp_trace_to_csv.py <run_dir>
    python udp_trace_to_csv.py <run_dir> --out custom.csv
"""
import csv
import os
import struct
import sys

REC_SIZE = 128
STATUS = {
    1: "IN_ORDER",
    2: "GAP_PENDING",
    3: "REORDERED",
    4: "DUPLICATE",
    5: "MISSING_FINAL",
    6: "INVALID_HEADER",
    7: "SOURCE_ERROR",
    8: "TRACE_OVERFLOW",
}
ERROR = {
    0: "",
    1: "TOO_SHORT", 2: "MAGIC", 3: "VERSION", 4: "HEADER_SIZE",
    5: "FORMAT", 6: "MASK_ZERO", 7: "FRAME_LENGTH", 8: "PAYLOAD_LENGTH",
    9: "FRAGMENT_TOTAL", 10: "FRAGMENT_NUMBER", 11: "FRAME_OFFSET",
    12: "PACKET_COUNT", 13: "FIRST_FLAG", 14: "LAST_FLAG", 15: "FLAG_BIT6",
}


def ipv4_str(v: int) -> str:
    return "%d.%d.%d.%d" % ((v >> 24) & 0xFF, (v >> 16) & 0xFF,
                            (v >> 8) & 0xFF, v & 0xFF) if v else ""


def load_blocks(path):
    blocks = {}
    if not os.path.exists(path):
        return blocks
    with open(path, "r", encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            try:
                blocks[int(row["block_id"])] = row
            except (KeyError, ValueError):
                pass
    return blocks


def main(argv):
    if len(argv) < 2:
        print("usage: udp_trace_to_csv.py <run_dir> [--out file.csv]")
        return 2

    run_dir = argv[1]
    out_path = os.path.join(run_dir, "packets.csv")
    if "--out" in argv:
        out_path = argv[argv.index("--out") + 1]

    bin_path = os.path.join(run_dir, "packets.bin")
    if not os.path.exists(bin_path):
        print("missing:", bin_path)
        return 1

    blocks = load_blocks(os.path.join(run_dir, "blocks.csv"))

    with open(bin_path, "rb") as f:
        header = f.read(64)
        if len(header) < 64 or header[:8] != b"KPTTRC1\x00":
            print("bad trace header")
            return 1
        rec_size = struct.unpack_from("<I", header, 8)[0]
        start_utc_us = struct.unpack_from("<Q", header, 16)[0]
        reorder_ms = struct.unpack_from("<I", header, 24)[0]
        steady_start_us = struct.unpack_from("<Q", header, 32)[0]
        if rec_size != REC_SIZE:
            print("unexpected record size:", rec_size)
            return 1

        counts = {}
        first_gap = None
        first_missing = None
        with open(out_path, "w", encoding="utf-8", newline="") as out:
            w = csv.writer(out)
            w.writerow([
                "capture_id", "config_seq", "rx_qpc_us", "rx_utc",
                "source_ip", "frame_number", "fragment_number",
                "fragment_total", "display_seq", "frame_offset",
                "packet_count", "datagram_bytes", "first_raw_index",
                "flags", "arrival_order", "status", "socket_ok", "header_ok",
                "buffered", "emitted", "queued", "written",
                "file_name", "file_offset", "error_code",
            ])

            while True:
                rec = f.read(REC_SIZE)
                if len(rec) < REC_SIZE:
                    break
                (magic, ver, rtype, status, stage, mask,
                 cap, cfg, frag, ftotal, frame, disp, foff, pcount,
                 dbytes, rawidx, src, arrival, rxus, blockid, blockoff,
                 flags, errcode, rate) = struct.unpack_from(
                    "<IHBBHHIIIIQQIIIQIIQQQII16xI4x", rec, 0)

                st_name = STATUS.get(status, str(status))
                counts[st_name] = counts.get(st_name, 0) + 1

                b = blocks.get(blockid)
                emitted = 1 if b else 0
                queued = int(b["queued"]) if b else 0
                written = int(b["written"]) if b else 0
                fname = b["file_name"] if b else ""

                socket_ok = 1 if (stage & 0x01) else 0
                header_ok = 1 if (stage & 0x02) else 0
                buffered = 1 if (stage & 0x04) else 0

                utc = ""
                if rxus:
                    utc_us = start_utc_us + (rxus - steady_start_us)
                    utc = "%.6f" % (utc_us / 1e6)

                if st_name == "GAP_PENDING" and first_gap is None:
                    first_gap = (frame, frag, disp, arrival, utc)
                if st_name == "MISSING_FINAL" and first_missing is None:
                    first_missing = (frame, frag, disp, ftotal)

                w.writerow([
                    cap, cfg, rxus, utc, ipv4_str(src), frame, frag,
                    ftotal, disp, foff, pcount, dbytes, rawidx,
                    "0x%x" % flags, arrival, st_name,
                    socket_ok, header_ok, buffered, emitted, queued, written,
                    fname, blockoff, ERROR.get(errcode, str(errcode)),
                ])

    total = sum(counts.values())
    print("records:", total)
    print("reorder_window_ms:", reorder_ms)
    for k in sorted(counts):
        print("  %-14s %d" % (k, counts[k]))
    print("first_gap:", first_gap if first_gap else "none")
    print("first_missing_final:", first_missing if first_missing else "none")
    print("csv:", out_path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
