"""compare.py <reference.png> <picture.png> <difference.png> [allowed average]: how much two pictures differ. Needs Pillow and numpy.

Writes both pictures and the difference (times 8) side by side. A larger picture is shrunk to the reference's size.
"""
import sys

import numpy as np
from PIL import Image

want = np.asarray(Image.open(sys.argv[1]).convert("RGB")).astype(int)
picture = Image.open(sys.argv[2]).convert("RGB")
if picture.width > want.shape[1]:  # Drawn at a higher resolution.
    picture = picture.resize((want.shape[1], want.shape[0]), Image.LANCZOS if picture.width % want.shape[1] else Image.BOX)
have = np.asarray(picture).astype(int)
if want.shape != have.shape:
    sys.exit(f"FAIL sizes differ: {want.shape} {have.shape}")
difference = np.abs(want - have)
worst = difference.max(axis=2)
Image.fromarray(np.concatenate([want, have, np.minimum(difference * 8, 255)], axis=1).astype(np.uint8)).save(sys.argv[3])
far = 100 * (worst > 16).mean()
print(f"average {difference.mean():.3f} of 255, {100 * (worst > 0).mean():.2f}% of pixels differ, "
      f"{100 * (worst > 4).mean():.2f}% by more than 4, {far:.3f}% by more than 16, most {worst.max()}")
if len(sys.argv) > 4:  # The largest average difference that passes.
    average = difference.mean()
    good = average <= float(sys.argv[4])
    print(f"{'PASS' if good else 'FAIL'} average difference {average:.3f} of 255, allowed {float(sys.argv[4])}")
    sys.exit(0 if good else 1)
