import serial, time, sys

port = sys.argv[1] if len(sys.argv) > 1 else 'COM32'
dur = float(sys.argv[2]) if len(sys.argv) > 2 else 22.0
out = sys.argv[3] if len(sys.argv) > 3 else r'F:\esp32\typewriter-s3\tools\boot-sd-retest.log'

s = serial.Serial(port, 115200, timeout=0.1)
time.sleep(0.2)
s.reset_input_buffer()
# USB-Serial-JTAG reset: assert RTS (EN low), release
s.setDTR(False)
s.setRTS(True)
time.sleep(0.15)
s.setRTS(False)
time.sleep(0.05)

buf = b''
t0 = time.time()
while time.time() - t0 < dur:
    d = s.read(8192)
    if d:
        buf += d
s.close()
open(out, 'wb').write(buf)
sys.stdout.reconfigure(encoding='utf-8', errors='replace')
print(buf.decode('utf-8', 'replace'))