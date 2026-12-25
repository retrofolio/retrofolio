"""经内置 HTTPD 把 tools/fonts_out 下 12 个字体 bundle 推到板载 SD /sdcard/fonts/。
用法:
  python push_font_bundles.py                 # 默认板子 <device-ip>
  python push_font_bundles.py <device-ip>    # 指定板子 IP
路由: POST /fonts?f=f<0..3>p<20|24|28>.bin，body = bundle 二进制（8.3 短名）。
上传后需重启设备生效；校验由 font_provider 启动/切换时做。
"""
import glob
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BASE = "http://" + (sys.argv[1] if len(sys.argv) > 1 else "<device-ip>")
DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fonts_out")

files = sorted(glob.glob(os.path.join(DIR, "f*p*.bin")))
if not files:
    print("no bundle found in", DIR)
    sys.exit(1)

ok = 0
for i, fp in enumerate(files, 1):
    name = os.path.basename(fp)
    data = open(fp, "rb").read()
    url = "%s/fonts?f=%s" % (BASE, urllib.parse.quote(name))
    req = urllib.request.Request(
        url, data=data, method="POST",
        headers={
            "Content-Type": "application/octet-stream",
            "Content-Length": str(len(data)),
        },
    )
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            resp.read()
            print("[%2d/%d] %s  %d B  HTTP %d" % (i, len(files), name, len(data), resp.status))
            ok += 1
    except urllib.error.HTTPError as e:
        print("[ERR] %s  HTTP %d: %s" % (name, e.code, e.read().decode("utf-8", "replace")[:140]))
    except Exception as e:
        print("[ERR] %s: %s" % (name, e))
    time.sleep(0.3)

print("\n%d/%d uploaded. 重启设备后生效。" % (ok, len(files)))
sys.exit(0 if ok == len(files) else 1)
