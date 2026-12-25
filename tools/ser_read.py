"""轻量串口日志读取（替代需要 TTY 的 idf_monitor）。
用法: python ser_read.py <PORT> <秒数> <输出文件>
只读，不主动复位板子；输出同时打印到 stdout 并追加到文件。
"""
import serial
import sys
import time

port = sys.argv[1] if len(sys.argv) > 1 else "COM28"
dur = int(sys.argv[2]) if len(sys.argv) > 2 else 600
out = sys.argv[3] if len(sys.argv) > 3 else None

ser = serial.Serial(port, 115200, timeout=1)
f = open(out, "ab") if out else None
end = time.time() + dur

try:
    while time.time() < end:
        n = ser.in_waiting
        if n:
            data = ser.read(n)
            if f:
                f.write(data)
                f.flush()
            sys.stdout.write(data.decode("utf-8", errors="replace"))
            sys.stdout.flush()
        else:
            time.sleep(0.05)
finally:
    ser.close()
    if f:
        f.close()
