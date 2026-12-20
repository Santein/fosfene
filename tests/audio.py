# SPDX-License-Identifier: GPL-3.0-only
"""On the CardputerZero, with a fake arecord: a kick drum at 120 BPM, then a broken microphone.
Usage: python3 audio.py PROGRAM OUTPUT_DIR"""
import os, struct, subprocess, sys, time
prog, out = sys.argv[1], sys.argv[2]; os.makedirs(out + "/bin", exist_ok=True)
fifo = out + "/keys"
if not os.path.exists(fifo): os.mkfifo(fifo)
fd = os.open(fifo, os.O_RDWR)
env = dict(os.environ, PATH=out + "/bin:" + os.environ["PATH"])
def fake(code):
    p = out + "/bin/arecord"; open(p, "w").write("#!/usr/bin/python3\n" + code); os.chmod(p, 0o755)
fake('''import math,sys,time,array
t0=time.time();n=0
while 1:
    a=array.array("h")
    for i in range(1600):
        p=(n%8000)/16000; n+=1
        a.append(int(9000*math.exp(-p*14)*math.sin(2*math.pi*70*p)))
    sys.stdout.buffer.write(a.tobytes()); sys.stdout.buffer.flush()
    time.sleep(max(0,t0+n/16000-time.time()))
''')
p = subprocess.Popen([prog, "--stats", "--input", fifo, "--seconds", "7"], env=env)
time.sleep(.5); os.write(fd, struct.pack("llHHi", 0, 0, 1, 4, 1)); time.sleep(5.5)
open(out + "/echo2.raw", "wb").write(open("/dev/fb0", "rb").read(108800))
print("exit", p.wait(5), "- now a broken microphone", flush=True)
fake("raise SystemExit(1)\n")
p = subprocess.Popen([prog, "--stats", "--input", fifo], env=env)
time.sleep(3); p.terminate(); print("exit on SIGTERM", p.wait(5))
