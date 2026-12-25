"""把 tools/dict_out/dict.bin 与 tools/fonts_out/*.bin 推到板载 SD。
用法: python push_sd_all.py [192.168.4.1]
路由: POST /dict（整体落 /sdcard/ime/dict.bin + .bak）、POST /fonts?f=<name>
"""
import glob
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BASE = "http://" + (sys.argv[1] if len(sys.argv) > 1 else "192.168.4.1")
TOOLS = os.path.dirname(os.path.abspath(__file__))

def post(url, data, timeout=60):
    req = urllib.request.Request(
        url, data=data, method="POST",
        headers={"Content-Type": "application/octet-stream",
                 "Content-Length": str(len(data))})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        body = r.read()
        return r.status, body

jobs = []
dict_path = os.path.join(TOOLS, "dict_out", "dict.bin")
if os.path.exists(dict_path):
    jobs.append(("dict", dict_path, "%s/dict" % BASE))
else:
    print("[WARN] 缺 dict.bin")

for fp in sorted(glob.glob(os.path.join(TOOLS, "fonts_out", "f*p*.bin"))):
    name = os.path.basename(fp)
    jobs.append((name, fp, "%s/fonts?f=%s" % (BASE, urllib.parse.quote(name))))

ok = 0
for i, (label, fp, url) in enumerate(jobs, 1):
    data = open(fp, "rb").read()
    try:
        st, body = post(url, data)
        print("[%2d/%d] %-12s %8d B  HTTP %d  %s" %
              (i, len(jobs), label, len(data), st, body.decode("utf-8", "replace")[:60]))
        ok += 1
    except urllib.error.HTTPError as e:
        print("[ERR] %-12s HTTP %d: %s" % (label, e.code, e.read().decode("utf-8", "replace")[:120]))
    except Exception as e:
        print("[ERR] %-12s %s" % (label, e))
    time.sleep(0.25)

print("\n%d/%d 已推送，重启设备后生效。" % (ok, len(jobs)))
sys.exit(0 if ok == len(jobs) else 1)