"""Live mirror of the Pager's screen over its USB-C serial connection, with mouse control.

Sends a single 0x01 trigger byte, reads back a 14-byte header (magic "SNAP",
width, height, stride, data size - all little-endian) followed by the raw
RGB565 framebuffer for whatever's currently on screen (menu or active app),
decodes it, and shows it in a window. Repeats a few times a second.

Mouse scroll over the window = turning the device's scroll wheel; left click =
pressing it. Arrow keys also turn the wheel (Up/Left = counter-clockwise,
Down/Right = clockwise), Enter presses it, and Backspace steps back a page or
stops whatever app is running - same as the physical Backspace key always has.
G and S are forwarded as those literal keypresses too (start/stop Wardrive,
same as on the device). There's no touch panel on this board, so that's the
real input model everything on screen already understands - there's no "click
this menu row" by position. The physical keyboard still works normally on the
device side the whole time.

Run:  python tools/screen_mirror.py COM18
"""
import struct
import sys
import time
import tkinter as tk

import numpy as np
import serial
from PIL import Image, ImageTk

REQUEST = b"\x01"
HEADER_FMT = "<4sHHHI"
HEADER_SIZE = struct.calcsize(HEADER_FMT)
POLL_MS = 150


def read_frame(ser):
    ser.write(REQUEST)
    hdr = ser.read(HEADER_SIZE)
    if len(hdr) != HEADER_SIZE:
        return None
    magic, w, h, stride, size = struct.unpack(HEADER_FMT, hdr)
    if magic != b"SNAP" or w == 0 or h == 0:
        return None
    data = ser.read(size)
    if len(data) != size:
        return None

    px = np.frombuffer(data, dtype="<u2").reshape(h, stride // 2)[:, :w]
    r5 = (px >> 11) & 0x1F
    g6 = (px >> 5) & 0x3F
    b5 = px & 0x1F
    rgb = np.dstack([
        (r5 << 3) | (r5 >> 2),
        (g6 << 2) | (g6 >> 4),
        (b5 << 3) | (b5 >> 2),
    ]).astype(np.uint8)
    return Image.fromarray(rgb, "RGB")


def send_wheel(ser, delta):
    ser.write(bytes([0x02, delta & 0xFF]))


def send_press(ser):
    ser.write(bytes([0x03]))


def send_back(ser):
    ser.write(bytes([0x04]))


def send_key(ser, ch):
    ser.write(bytes([0x05, ord(ch)]))


def open_port(port):
    # Opening a serial port normally asserts DTR/RTS, and this board's native USB stack treats
    # that line change as a reset trigger (the same mechanism esptool uses to drop it into the
    # bootloader) - so the device would reboot every time this script started. Setting dtr/rts
    # to False *before* opening avoids that toggle.
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.timeout = 2
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "COM18"
    ser = open_port(port)
    time.sleep(0.3)   # USB CDC needs a beat after opening before it reliably talks back

    root = tk.Tk()
    root.title("Trash App - screen mirror")
    label = tk.Label(root, bg="black", cursor="hand2")
    label.pack()

    def tick():
        img = read_frame(ser)
        if img is not None:
            photo = ImageTk.PhotoImage(img)
            label.configure(image=photo)
            label.image = photo   # keep a reference, Tkinter won't otherwise
        root.after(POLL_MS, tick)

    def on_wheel(event):
        # Windows reports delta in multiples of 120; +1 click per notch, same sign as the
        # firmware's physical wheel ("+ = clockwise").
        send_wheel(ser, 1 if event.delta > 0 else -1)

    def on_wheel_linux(event):
        send_wheel(ser, 1 if event.num == 4 else -1)

    def on_click(_event):
        send_press(ser)
        root.focus_set()   # keep keyboard focus on the window so the arrow/Enter/Backspace binds below keep firing

    label.bind("<MouseWheel>", on_wheel)       # Windows / macOS
    label.bind("<Button-4>", on_wheel_linux)   # Linux scroll up
    label.bind("<Button-5>", on_wheel_linux)   # Linux scroll down
    label.bind("<Button-1>", on_click)         # left click = wheel press

    root.bind("<Up>", lambda e: send_wheel(ser, -1))
    root.bind("<Left>", lambda e: send_wheel(ser, -1))
    root.bind("<Down>", lambda e: send_wheel(ser, 1))
    root.bind("<Right>", lambda e: send_wheel(ser, 1))
    root.bind("<Return>", lambda e: send_press(ser))
    root.bind("<BackSpace>", lambda e: send_back(ser))
    root.bind("<Key-g>", lambda e: send_key(ser, "g"))   # start Wardrive (or whichever app binds G)
    root.bind("<Key-s>", lambda e: send_key(ser, "s"))   # stop it
    root.focus_set()

    tick()
    try:
        root.mainloop()
    finally:
        ser.close()


if __name__ == "__main__":
    main()
