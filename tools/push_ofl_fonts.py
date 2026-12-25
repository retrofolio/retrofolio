import urllib.request, os, sys
BASE = "http://<device-ip>"
OUT  = r"F:\esp32\typewriter-s3\tools\fonts_out"
jobs = [("f0p24_siyuan.bin", "f0p24.bin"), ("f3p24.bin", "f3p24.bin"), ("f4p24.bin", "f4p24.bin")]
for src, dst in jobs:
    p = os.path.join(OUT, src)
    data = open(p, "rb").read()
    req = urllib.request.Request(BASE + "/fonts?f=" + dst, data=data, method="POST",
                                 headers={"Content-Type": "application/octet-stream",
                                          "Content-Length": str(len(data))})
    try:
        r = urllib.request.urlopen(req, timeout=90)
        print(dst, r.status, r.read()[:80], len(data))
    except Exception as e:
        print(dst, "ERR", e)