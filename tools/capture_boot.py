"""一次性抓取 ESP32-S3 启动日志：打开串口、硬复位、读 N 秒存盘并回显。
用法:
  python capture_boot.py COM28 boot.log 18            # RTS 硬复位后抓取
  python capture_boot.py COM28 boot.log 18 listen      # 只监听不复位（esptool hard reset 后立刻抓）
复刻 esptool HardReset(uses_usb=True)：RTS 复位 0.2s → 释放 0.2s；
Windows workaround：改 RTS 后附带一次 DTR dummy 下发控制行状态。
"""
import serial
import sys
import time

port = sys.argv[1] if len(sys.argv) > 1 else "COM28"
out = sys.argv[2] if len(sys.argv) > 2 else "boot.log"
secs = int(sys.argv[3]) if len(sys.argv) > 3 else 18
listen_only = len(sys.argv) > 4 and sys.argv[4] == "listen"


def set_rts(s, state):
    s.setRTS(state)
    # Windows usbser.sys workaround: 附带一次 DTR dummy，让控制行状态请求带上 RTS
    s.setDTR(s.dtr)


s = serial.Serial(port, 115200, timeout=0.2)
time.sleep(0.1)
if not listen_only:
    set_rts(s, True)   # EN->LOW 复位
    time.sleep(0.2)
    set_rts(s, False)  # EN->HIGH 释放
    time.sleep(0.2)

buf = []
end = time.time() + secs
while time.time() < end:
    n = s.in_waiting
    if n:
        buf.append(s.read(n))
    else:
        time.sleep(0.05)
s.close()

raw = b"".join(buf)
with open(out, "wb") as f:
    f.write(raw)

text = raw.decode("utf-8", errors="replace")
print(text)
print("\n=== captured %d bytes -> %s ===" % (len(raw), out))
