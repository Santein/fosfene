# SPDX-License-Identifier: GPL-3.0-only
"""On the CardputerZero: press the keys through a fifo and capture the screen.
Usage: python3 screens.py PROGRAM OUTPUT_DIR"""
import os, struct, subprocess, sys, time
prog, out = sys.argv[1], sys.argv[2]; os.makedirs(out, exist_ok=True)
fifo = out + "/keys"
if not os.path.exists(fifo): os.mkfifo(fifo)
fd = os.open(fifo, os.O_RDWR)
K = dict(ESC=1, N1=2, N2=3, N3=4, P=25, T=20, A=30, S=31, D=32, F=33, G=34, H=35, M=50, SPACE=57, BACK=14, RIGHT=106, HELP=138,
         N4=5, N5=6, N6=7, N7=8, N8=9)
def key(k, v): os.write(fd, struct.pack("llHHi", 0, 0, 1, K[k], v))
def tap(k): key(k, 1); time.sleep(.05); key(k, 0)
def grab(): return open("/dev/fb0", "rb").read(108800)
def shot(n): open(f"{out}/{n}.raw", "wb").write(grab())
def mics(): return subprocess.run(["pgrep", "-c", "-P", str(p.pid), "arecord"], capture_output=True, text=True).stdout.strip()
def check(what, ok): print("ok  " if ok else "FAIL", what, flush=True)
before = grab()
log = open(out + "/stats.log", "w+")
p = subprocess.Popen([prog, "--stats", "--input", fifo], stderr=log)
def state(): return open(out + "/stats.log").read().splitlines()[-1]
time.sleep(1.5); shot("start"); check("microphone runs", mics() == "1")
for n, s in (("N1", "plasma"), ("N2", "tunnel"), ("N3", "echo"), ("N4", "stars"),
             ("N5", "fire"), ("N6", "kaleidoscope"), ("N7", "blobs"), ("N8", "spectrum")):
    tap(n); time.sleep(2.5); shot(s)
tap("H"); time.sleep(.3); shot("help"); tap("HELP"); time.sleep(.2)
tap("N2"); tap("P")
for k, s in (("A", "strobe"), ("S", "invert"), ("F", "zoom")):
    key(k, 1); time.sleep(.6); shot(s); key(k, 0); time.sleep(.2)
tap("N1"); tap("P"); tap("P"); key("D", 1); time.sleep(2); shot("mirror"); key("D", 0)
tap("N2"); tap("P"); key("G", 1); time.sleep(2); shot("glitch"); key("G", 0)
key("RIGHT", 1); time.sleep(.6); key("RIGHT", 0); shot("arrow")
tap("M"); time.sleep(.4); check("M stops the capture", mics() == "0"); shot("mic_off")
tap("M"); time.sleep(.4); check("M starts it again", mics() == "1")
for _ in range(4): tap("M"); time.sleep(.1)
time.sleep(.4); check("one capture after quick presses", mics() == "1")
for _ in range(5): tap("SPACE"); time.sleep(.35)
shot("tempo"); tap("T"); time.sleep(.3); shot("tilt")
tap("N5"); tap("M"); key("BACK", 1); time.sleep(1.5); shot("panic"); key("BACK", 0); time.sleep(2.6)
check("a short press resets nothing", "scene 5" in state() and mics() == "0")
key("BACK", 1); time.sleep(3.3); shot("normal"); key("BACK", 0); time.sleep(2.6)
check("panic resets everything", "scene 1 pal 0 tempo 120" in state() and mics() == "1")
p_log = open(out + "/stats.log").read(); print(p_log)
tap("ESC"); check("clean exit", p.wait(5) == 0); time.sleep(.2)
check("screen restored", grab() == before)
