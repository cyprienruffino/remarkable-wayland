#!/usr/bin/env python3
"""A stand-in for AppLoad's framebuffer, to try remarkable-wayland on a PC.

Listens on /tmp/qtfb.sock as AppLoad does, gives the client a Paper Pro
framebuffer (RGB565, 1620x2160), and logs the rectangles it sends. On
SIGUSR1, and on exit, saves the framebuffer as a PPM image. Lines on stdin
send input: "touch X Y", "pen X Y" (a tap), "drag X1 Y1 X2 Y2" (pen),
"key Q" (AppLoad's on-screen keyboard: a Qt key, as a number or a
character), "rotate R" (0, L90 1, R90 2, 180 3), "save".

    python3 tools/fake-appload.py out.ppm &
    QTFB_KEY=1 remarkable-wayland -- gtk4-widget-factory
"""
import mmap
import os
import select
import signal
import socket
import struct
import sys
import time

SOCKET = "/tmp/qtfb.sock"
WIDTH, HEIGHT = 1620, 2160
SIZE = WIDTH * HEIGHT * 2
CLIENT = struct.Struct("<B3x5i")  # struct qtfb_client_message, 24 bytes
OUT = sys.argv[1] if len(sys.argv) > 1 else "fake-appload.ppm"

shm_name = "qtfb_4242"
fd = os.open("/dev/shm/" + shm_name, os.O_RDWR | os.O_CREAT | os.O_TRUNC, 0o666)
os.ftruncate(fd, SIZE)
fb = mmap.mmap(fd, SIZE)
fb[:] = b"\xff" * SIZE


def save(*_):
    rgb = bytearray(WIDTH * HEIGHT * 3)
    px = memoryview(fb).cast("H")
    for i in range(WIDTH * HEIGHT):
        p = px[i]
        rgb[3 * i] = (p >> 8) & 0xF8
        rgb[3 * i + 1] = (p >> 3) & 0xFC
        rgb[3 * i + 2] = (p << 3) & 0xF8
    with open(OUT, "wb") as f:
        f.write(b"P6 %d %d 255\n" % (WIDTH, HEIGHT) + rgb)
    print(f"saved {OUT}", flush=True)


signal.signal(signal.SIGUSR1, save)

if os.path.exists(SOCKET):
    os.unlink(SOCKET)
server = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
server.bind(SOCKET)
server.listen(1)
print("waiting on", SOCKET, flush=True)
conn, _ = server.accept()


def send_input(kind, dev, x, y, d=0):
    # struct qtfb_server_message: type, then the union at offset 8
    conn.send(struct.pack("<B7x5i4x", 4, kind, dev, x, y, d))


updates = 0
pixels = 0
try:
    while True:
        r, _, _ = select.select([conn, sys.stdin], [], [])
        if sys.stdin in r:
            line = sys.stdin.readline().rstrip("\n")
            words = line.split()
            if not words:
                continue
            if words[0] == "touch":
                x, y = int(words[1]), int(words[2])
                send_input(0x10, 1, x, y)
                time.sleep(0.05)
                send_input(0x11, 1, x, y)
            elif words[0] == "pen":
                x, y = int(words[1]), int(words[2])
                send_input(0x20, 0, x, y, 2000)
                time.sleep(0.05)
                send_input(0x21, 0, x, y)
            elif words[0] == "drag":
                x1, y1, x2, y2 = map(int, words[1:5])
                send_input(0x20, 0, x1, y1, 2000)
                for i in range(1, 11):
                    send_input(0x22, 0, x1 + (x2 - x1) * i // 10, y1 + (y2 - y1) * i // 10, 2000)
                    time.sleep(0.03)
                send_input(0x21, 0, x2, y2)
            elif words[0] == "key":
                k = line[4:] or " "
                code = int(k, 0) if k[0].isdigit() and len(k) > 1 else ord(k)
                send_input(0x40, 0, code, 0)
                send_input(0x41, 0, code, 0)
            elif words[0] == "rotate":
                conn.send(struct.pack("<B7xii16x", 7, 0, int(words[1])))
            elif words[0] == "save":
                save()
            continue
        msg = conn.recv(64)
        if not msg:
            break
        kind = msg[0]
        if kind == 0:  # initialize: reply with the framebuffer
            conn.send(struct.pack("<B7xi4xQ8x", 0, 4242, SIZE))
            conn.send(struct.pack("<B7xii16x", 8, 0, 0))  # device state: rotation 0
            print("client initialised", flush=True)
        elif kind == 1:
            _, t, x, y, w, h = CLIENT.unpack(msg[:24])
            updates += 1
            pixels += w * h
            print(f"update {x},{y} {w}x{h}", flush=True)
        elif kind == 5:
            mode = struct.unpack("<i", msg[4:8])[0]
            print(f"refresh mode {mode}", flush=True)
        elif kind == 3:
            print("client terminated", flush=True)
            break
finally:
    print(f"{updates} updates, {pixels} pixels", flush=True)
    save()
    os.unlink(SOCKET)
    os.unlink("/dev/shm/" + shm_name)
