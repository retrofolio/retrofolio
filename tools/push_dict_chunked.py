#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""分块把词典推给设备（D231 起 /pdict 支持 off/end 续传）。

用法：
  python tools/push_dict_chunked.py en tools/dict_out_rich/dict_en.bin [--host <device-ip>]
  python tools/push_dict_chunked.py cn tools/dict_out_rich/dict_cn.bin

为什么要分块：72MB 单条长连接在真机上会被链路掐断（curl 报 recv failed），
分 4MB 一块、每块失败重试，断了也只是重推这一块。
"""
import argparse
import http.client
import os
import sys
import time

CHUNK = 2 * 1024 * 1024
RETRY = 5


def push_chunk(host, direction, off, data, end, timeout=180):
    conn = http.client.HTTPConnection(host, 80, timeout=timeout)
    url = "/pdict?f=%s&off=%d&end=%d" % (direction, off, 1 if end else 0)
    conn.request("POST", url, body=data, headers={"Content-Type": "application/octet-stream"})
    resp = conn.getresponse()
    body = resp.read().decode("utf-8", "replace")
    conn.close()
    return resp.status, body.strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("direction", choices=["en", "cn"])
    ap.add_argument("path")
    ap.add_argument("--host", default="<device-ip>")
    args = ap.parse_args()

    total = os.path.getsize(args.path)
    print("push %s %d bytes (%.1f MB) chunk %d KB" %
          (args.path, total, total / 1048576.0, CHUNK // 1024), flush=True)

    off = 0
    t0 = time.time()
    with open(args.path, "rb") as f:
        while off < total:
            f.seek(off)
            data = f.read(min(CHUNK, total - off))
            end = (off + len(data)) >= total
            ok = False
            for attempt in range(1, RETRY + 1):
                try:
                    st, body = push_chunk(args.host, args.direction, off, data, end)
                except Exception as e:                      # noqa: BLE001
                    st, body = 0, "exc %s" % e
                if st == 200 and (body.startswith("ok")):
                    ok = True
                    break
                print("  chunk @%d attempt %d failed: %s %s" % (off, attempt, st, body), flush=True)
                time.sleep(2)
            if not ok:
                print("ABORT at %d" % off, flush=True)
                return 1
            off += len(data)
            rate = off / max(time.time() - t0, 1e-6) / 1024.0
            print("  %d/%d (%.1f%%) %.0f KB/s" % (off, total, off * 100.0 / total, rate), flush=True)

    print("DONE", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())