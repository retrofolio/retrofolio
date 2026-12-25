"""烧录（hard reset）后由同一进程立刻打开串口监听，省去再起一个 python 的冷启动间隙，
尽量覆盖 ROM/bootloader/app_main 早期段（含 font_provider 初始化日志）。
用法: python capture_after_flash.py COM28 boot.log 20
"""
import subprocess
import sys
import time

import serial

PY = r"D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe"
BUILD = r"F:\esp32\typewriter-s3\build"

port = sys.argv[1] if len(sys.argv) > 1 else "COM28"
out = sys.argv[2] if len(sys.argv) > 2 else "boot.log"
secs = int(sys.argv[3]) if len(sys.argv) > 3 else 20

esptool = [
    PY, "-m", "esptool", "--chip", "esp32s3", "-p", port, "-b", "460800",
    "--before", "default_reset", "--after", "hard_reset", "write_flash",
    "--flash_mode", "dio", "--flash_size", "16MB", "--flash_freq", "80m",
    "0x0", "bootloader/bootloader.bin",
    "0x8000", "partition_table/partition-table.bin",
    "0x10000", "typewriter-s3.bin",
]
p = subprocess.run(esptool, cwd=BUILD, capture_output=True, text=True)
tail = (p.stdout or "")[-600:]
print("=== esptool ===\n" + tail)
if p.returncode != 0:
    print("=== esptool stderr ===\n" + (p.stderr or "")[-400:])
    sys.exit(p.returncode)

# esptool 已 hard reset；立刻重试打开串口（USB-JTAG 口可能短暂占用）。
s = None
for attempt in range(10):
    try:
        s = serial.Serial(port, 115200, timeout=0.2)
        break
    except serial.SerialException as e:
        print("open retry %d: %s" % (attempt + 1, e))
        time.sleep(0.15)
if s is None:
    print("cannot open", port)
    sys.exit(1)

end = time.time() + secs
buf = []
print("=== monitor (%ds) ===" % secs)
while time.time() < end:
    data = s.read_all()
    if data:
        text = data.decode("utf-8", "replace")
        buf.append(text)
        print(text, end="")
s.close()

with open(out, "wb") as f:
    f.write("".join(buf).encode("utf-8", "replace"))
print("\n=== captured ->", out, "===")
