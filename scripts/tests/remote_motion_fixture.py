"""Run on a test desktop shared by RDP and VNC. Press Escape to close.

Send the same sequence of left clicks from each client. Each press toggles
the marker. The eight cells below it encode the low byte of the 60 Hz source
clock, least significant bit on the left. Count visible code changes in the
client recording, excluding its toolbar and diagnostics.
"""
import argparse
import time
import tkinter as tk


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--width', type=int, default=2560)
    parser.add_argument('--height', type=int, default=1440)
    args = parser.parse_args()
    if args.width < 1628 or args.height < 1200:
        parser.error('screen must include the click marker and frame counter')
    root = tk.Tk()
    root.title("RDP and VNC motion comparison")
    root.geometry(f"{args.width}x{args.height}+0+0")
    root.overrideredirect(True)
    root.bind("<Escape>", lambda event: root.destroy())
    canvas = tk.Canvas(root, width=args.width, height=args.height, bg="#192128", highlightthickness=0)
    canvas.pack()
    for i in range(52):
        canvas.create_text(60, 28 * i, anchor="nw", tags="list", fill="#f0f0f0",
                           font=("DejaVu Sans", 15),
                           text=f"{i + 1:02}   Project activity    Review document, check layout, update the order")
    marker = canvas.create_rectangle(1500, 1040, 1628, 1136, fill="#ff00ff", outline="")
    cells = [canvas.create_rectangle(1500 + i * 16, 1150, 1516 + i * 16, 1200, outline="")
             for i in range(8)]
    clicks = 0

    def click(event):
        nonlocal clicks
        clicks += 1
        canvas.itemconfigure(marker, fill="#00ff00" if clicks % 2 else "#ff00ff")
        print("click", time.time(), event.x, event.y, flush=True)

    canvas.bind("<ButtonPress-1>", click)
    start = time.monotonic()
    previous = 0

    def tick():
        nonlocal previous
        frame = int((time.monotonic() - start) * 60)
        y = abs(frame % 120 - 60) * 3
        canvas.move("list", 0, y - previous)
        previous = y
        for bit, cell in enumerate(cells):
            canvas.itemconfigure(cell, fill="white" if frame & (1 << bit) else "black")
        root.after(16, tick)

    tick()
    root.mainloop()


if __name__ == "__main__":
    main()
