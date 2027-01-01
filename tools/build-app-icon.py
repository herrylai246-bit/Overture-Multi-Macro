"""Convert the supplied pixel-art PNG to a transparent, multi-size Windows ICO.

Requires Pillow only when regenerating the committed icon; app builds use app.ico.
"""
from io import BytesIO
from pathlib import Path
import struct

from PIL import Image

root = Path(__file__).resolve().parents[1]
source = Image.open(root / 'res' / 'app-icon.png').convert('RGBA')
edge = max(source.size)
canvas = Image.new('RGBA', (edge, edge), (0, 0, 0, 0))
canvas.paste(source, ((edge - source.width) // 2, (edge - source.height) // 2))
sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
frames = []
for size in sizes:
    stream = BytesIO()
    canvas.resize((size, size), Image.Resampling.NEAREST).save(stream, format='PNG')
    frames.append(stream.getvalue())

offset = 6 + 16 * len(frames)
directory = []
for size, frame in zip(sizes, frames):
    directory.append(struct.pack('<BBBBHHII', size % 256, size % 256,
                                 0, 0, 1, 32, len(frame), offset))
    offset += len(frame)
output = struct.pack('<HHH', 0, 1, len(frames)) + b''.join(directory) + b''.join(frames)
(root / 'res' / 'app.ico').write_bytes(output)
icon = Image.open(root / 'res' / 'app.ico')
assert icon.ico.sizes() == {(size, size) for size in sizes}
assert all(icon.ico.getimage((size, size)).getpixel((0, 0))[3] == 0 for size in sizes)
print('Generated app.ico with transparent pixel-art frames:', ', '.join(map(str, sizes)))
