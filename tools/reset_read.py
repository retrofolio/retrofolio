"""复位板子并从 0 时刻抓启动日志。
用法: python reset_read.py <PORT> <秒数> <输出文件>
同一进程先经 RTS 拉 EN 复位，再持续读串口，避免双进程抢占串口。
"""
import serial
import sys
import time

port = sys.argv[1] if len(sys.argv) > 1 else "COM28"
dur = int(sys.argv[2]) if len(sys.argv) > 2 else 15
out = sys.argv[3] if len(sys.argv) > 3 else None

ser = serial.Serial(port, 115200, timeout=1)
# RTS 控制 EN：拉低复位，释放跑起来
ser.setRTS(True)
time.sleep(0.12)
ser.setRTS(False)
time.sleep(0.05)

f = open(out, "wb") if out else None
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
            time.sleep(0.03)
finally:
    ser.close()
    if f:
        f.close()
