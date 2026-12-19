#!/usr/bin/env python3
"""Draw support/icon.png: a floppy with a circular "back in time" arrow.
make_icon.py turns it into the Workbench .info (dark -> black, light ->
white, grey -> transparent).  Re-run only when changing the look."""
import os
from PIL import Image, ImageDraw

W, H = 36, 40
GREY, BLACK, WHITE = (170, 170, 170), (0, 0, 0), (255, 255, 255)
img = Image.new("RGB", (W, H), GREY)
d = ImageDraw.Draw(img)
# floppy body
d.polygon([(3, 3), (28, 3), (32, 7), (32, 36), (3, 36)], outline=BLACK, fill=WHITE)
# shutter
d.rectangle([9, 3, 24, 13], outline=BLACK, fill=WHITE)
d.rectangle([18, 5, 21, 11], fill=BLACK)
# label area with a circular arrow
d.rectangle([7, 18, 28, 34], outline=BLACK, fill=WHITE)
d.arc([11, 20, 25, 33], start=200, end=500, fill=BLACK, width=2)
d.polygon([(10, 22), (15, 25), (10, 28)], fill=BLACK)
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "icon.png")
img.save(out)
print("wrote", out)
