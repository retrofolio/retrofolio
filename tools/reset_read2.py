"""进程内 esptool 连接 -> 硬复位 -> 复用同一串口句柄读固件启动日志。
用法: python reset_read2.py <PORT> <秒数> <输出文件>
避免外部 Python 进程冷启动错过固件启动头。
"""
import esptool
import sys
import time

port = sys.argv[1] if len(sys.argv) > 1 else "COM28"
dur = int(sys.argv[2]) if len(sys.argv) > 2 else 15
out = sys.argv[3] if len(sys.argv) > 3 else None

esp = esptool.get_default_connected_device(
    [port], port=port, connect_attempts=3, initial_baud=115200)

# 断开 stub，硬复位跑固件
esp.hard_reset()
ser = esp._port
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
