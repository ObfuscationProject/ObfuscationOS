"""Generate decoder fixtures with independent filters, packing and interlace passes."""
import base64
import struct
import subprocess
import sys
import zlib

stream = bytearray()


def words(*values):
    stream.extend(struct.pack(">" + "I" * len(values), *values))


def fixture(data, w=0, h=0, checks=None, orientation=1, step=1, mutate=48, animation=None):
    frames = animation or ([(0, checks)] if checks else [])
    words(len(data), w, h, orientation, step, len(frames), mutate)
    stream.extend(data)
    for delay, samples in frames:
        words(delay, len(samples))
        for index, expected in samples.items():
            words(index, expected)


def chunk(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))


def header(w, h, depth, kind, passes):
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, kind, 0, 0, passes))


def png(kind, depth, interlace):
    w, h = 17, 19
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[kind]
    top = (1 << depth) - 1
    raw, pixels = bytearray(), {}
    prefix = header(w, h, depth, kind, interlace)
    if kind == 3:
        prefix += chunk(b"PLTE", bytes([255, 0, 0, 0, 255, 0])) + chunk(b"tRNS", bytes([0, 123]))
    elif kind in (0, 2):
        prefix += chunk(b"tRNS", b"\x00\x00" * channels)
    passes = [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
              (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)] if interlace else [(0, 0, 1, 1)]
    for x0, y0, dx, dy in passes:
        last = bytes(8 * w)
        for y in range(y0, h, dy):
            bits = ""
            for x in range(x0, w, dx):
                v = [(x * 41 + y * 79 + k * 1703) & top for k in range(channels)]
                if not x and not y:
                    v = [0] * channels
                if kind == 3:
                    v = [(x + y) % 2]
                bits += "".join(f"{c:0{depth}b}" for c in v)
                rgb = [(c * 255 + top // 2) // top for c in v]
                alpha = rgb[-1] if kind in (4, 6) else 255 if any(v) else 0
                if kind in (0, 4):
                    rgb = rgb[:1] * 3
                if kind == 3:
                    alpha, rgb = 123 * v[0], [0, 255, 0]
                pixels[y * w + x] = (alpha << 24) + sum(((c * alpha + 127) // 255) << shift
                                                       for c, shift in zip(rgb, (16, 8, 0)))
            row = int(bits.ljust((len(bits) + 7) // 8 * 8, "0"), 2).to_bytes((len(bits) + 7) // 8, "big")
            step = (channels * depth + 7) // 8
            raw.append(y % 5)
            for i, value in enumerate(row):
                a, b, c = row[i-step] if i >= step else 0, last[i], last[i-step] if i >= step else 0
                paeth = min((a, b, c), key=lambda p: abs(a + b - c - p))
                raw.append((value - [0, a, b, (a+b)//2, paeth][y % 5]) % 256)
            last = row
    packed = zlib.compress(raw, 0 if kind == 2 and not interlace else 9)
    def assembled(body):
        return prefix + chunk(b"IDAT", body[:3]) + chunk(b"IDAT", body[3:]) + chunk(b"IEND", b"")
    fixture(assembled(packed), w, h, pixels)
    # Recompute the PNG CRC to get mutations through to the inflater.
    for i in range(2, len(packed), 1 + len(packed) // 12):
        changed = bytearray(packed)
        changed[i] ^= 128
        fixture(assembled(changed), mutate=0) if i >= len(packed)-4 else malformed(assembled(changed))


def malformed(data):
    # Even a valid alternate deflate encoding must be safe to consume.
    words(len(data), 0, 0, 0, 0, 0xffffffff, 0)
    stream.extend(data)


for color, depths in ((0, [1, 2, 4, 8, 16]), (2, [8, 16]), (3, [1, 2, 4, 8]), (4, [8, 16]), (6, [8, 16])):
    for bits in depths:
        for adam in range(2):
            png(color, bits, adam)

# 19 by 21 RGB ramp encoded both ways with Java ImageIO, 4:2:0.
baseline = base64.b64decode("""
/9j/4AAQSkZJRgABAgAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcp
LDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy
MjIyMjIyMjIyMjIyMjL/wAARCAAVABMDASIAAhEBAxEB/8QAHwAAAQUBAQEBAQEAAAAAAAAAAAECAwQFBgcICQoL/8QAtRAA
AgEDAwIEAwUFBAQAAAF9AQIDAAQRBRIhMUEGE1FhByJxFDKBkaEII0KxwRVS0fAkM2JyggkKFhcYGRolJicoKSo0NTY3ODk6
Q0RFRkdISUpTVFVWV1hZWmNkZWZnaGlqc3R1dnd4eXqDhIWGh4iJipKTlJWWl5iZmqKjpKWmp6ipqrKztLW2t7i5usLDxMXG
x8jJytLT1NXW19jZ2uHi4+Tl5ufo6erx8vP09fb3+Pn6/8QAHwEAAwEBAQEBAQEBAQAAAAAAAAECAwQFBgcICQoL/8QAtREA
AgECBAQDBAcFBAQAAQJ3AAECAxEEBSExBhJBUQdhcRMiMoEIFEKRobHBCSMzUvAVYnLRChYkNOEl8RcYGRomJygpKjU2Nzg5
OkNERUZHSElKU1RVVldYWVpjZGVmZ2hpanN0dXZ3eHl6goOEhYaHiImKkpOUlZaXmJmaoqOkpaanqKmqsrO0tba3uLm6wsPE
xcbHyMnK0tPU1dbX2Nna4uPk5ebn6Onq8vP09fb3+Pn6/9oADAMBAAIRAxEAPwDyix0np8tdLY6T0+WtSx0np8tdLY6T0+Wn
CZtk+a7amEmk/IPloruU0n5B8tFdHOfbrNdNylY2UXFdJY2UXFFFcED8SyepLTU3Uso9goooroPt1Ulbc//Z
""")
progressive = base64.b64decode("""
/9j/4AAQSkZJRgABAgAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwcKDcp
LDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy
MjIyMjIyMjIyMjIyMjL/wgARCAAVABMDASIAAhEBAxEB/8QAGAABAQEBAQAAAAAAAAAAAAAAAAUEAwb/xAAYAQACAwAAAAAA
AAAAAAAAAAADBQACBv/aAAwDAQACEAMQAAAB8nT1UpfCuCO+NIBidwI7/8QAGRAAAwEBAQAAAAAAAAAAAAAAAAIDARMS/9oA
CAEBAAEFAkkJI5CSEkchEwRMPGH/xAAZEQADAAMAAAAAAAAAAAAAAAAAAQQCEhT/2gAIAQMBAT8BjqOojyZsz//EABcRAQEB
AQAAAAAAAAAAAAAAAAEAEBH/2gAIAQIBAT8BG7Gf/8QAFBABAAAAAAAAAAAAAAAAAAAAMP/aAAgBAQAGPwIf/8QAGhAAAgMB
AQAAAAAAAAAAAAAAAGEBITEQEf/aAAgBAQABPyFYsiuCxZFc7JHgf//aAAwDAQACAAMAAAAQmPA9/8QAGBEAAwEBAAAAAAAA
AAAAAAAAACExARH/2gAIAQMBAT8QizFogzOFP//EABQRAQAAAAAAAAAAAAAAAAAAACD/2gAIAQIBAT8QH//EABcQAQEBAQAA
AAAAAAAAAAAAAAAhMRH/2gAIAQEAAT8QwMCUwMCUjRua/9k=
""")
for i, jpeg in enumerate((baseline, progressive)):
    order = "<>"[i]
    tiff = (b"II", b"MM")[i] + struct.pack(order + "HIHHHIHH", 42, 8, 1, 274, 3, 1, 6+i, 0)
    exif = b"Exif\0\0" + tiff
    data = jpeg[:2] + b"\xff\xe1" + struct.pack(">H", len(exif)+2) + exif + jpeg[2:]
    fixture(data, 19, 21, {0: 0xff030002, 199: 0xff6c726e, 398: 0xffe3dce3}, 6+i, mutate=800)
    fixture(jpeg[:-2])
    fixture(jpeg[:-2] + b"\0\0" + jpeg[-2:], 19, 21, {0: 0xff030002, 199: 0xff6c726e})
    fixture(jpeg[:2] + b"\xff\xe1\0\x10Exif\0\0II*\0\xff\xff\xff\xff" + jpeg[2:], 19, 21, {0: 0xff030002})



def segment(marker, body):
    return b"\xff" + bytes([marker]) + struct.pack(">H", len(body) + 2) + body


def entropy(bits):
    packed = int(bits.ljust((len(bits) + 7) // 8 * 8, "1"), 2).to_bytes((len(bits) + 7) // 8, "big")
    return packed.replace(b"\xff", b"\xff\0")


# The largest coefficients with the largest quantizers overflowed the 64-bit transform.
one = b"\x01" + bytes(15)
fixture(b"\xff\xd8" + segment(0xdb, b"\x10" + b"\xff" * 128) + segment(0xc2, b"\x08\0\x08\0\x08\x01\x01\x11\0")
        + segment(0xc4, b"\0" + one + b"\x0b" + b"\x10" + one + b"\x0a")
        + segment(0xda, b"\x01\x01\0\0\0\x0d") + entropy("0" + "1" * 11)
        + segment(0xda, b"\x01\x01\0\x01\x3f\x0d") + entropy(("0" + "1" * 10) * 63) + b"\xff\xd9",
        8, 8, {0: 0xffffffff}, mutate=400)

gif = b"GIF89a\x02\0\x01\0\x80\0\0\xff\0\0\0\xff\0"
red, green = 0xffff0000, 0xff00ff00


def frame(x, index, disposal):
    return (b"!\xf9\x04" + bytes([disposal << 2]) + b"\x05\0\0\0," + bytes([x]) +
            b"\0\0\0\x01\0\x01\0\0\x02\x02" + bytes([68 + index*8, 1, 0]))


frames = frame(0, 0, 1) + frame(0, 1, 3) + frame(1, 1, 2) + frame(0, 1, 1) + b";"
expected = [(50, {0: red, 1: 0}), (50, {0: green}), (50, {0: red, 1: green}), (0, {0: green, 1: 0})]
fixture(gif + frames, 2, 1, animation=expected, mutate=400)
loop = b"!\xff\x0bNETSCAPE2.0\x03\x01\0\0\0"
fixture(gif + loop + frames, 2, 1, animation=(expected[:-1] + [(50, expected[-1][1])])*2)
fixture(gif + frames[:-1], 2, 1, animation=expected)
fixture(gif + loop + frame(0, 0, 1) + b";", 2, 1, {0: red, 1: 0})
fixture(gif + frame(2, 1, 1) + b";")
fixture(gif + frame(1, 1, 1)[:-3])

bmp = b"BM" + struct.pack("<IHHIIIIHHIIIIII", 62, 0, 0, 54, 40, 1, 2, 1, 24, 0, 8, 0, 0, 0, 0)
fixture(bmp + b"\0\0\xff\0\0\xff\0\0", 1, 2, {0: green, 1: red})
fixture(bmp + b"\0"*7)
fixture(b"P2\n# gray\n2 1 15\n15 8", 2, 1, {0: 0xffffffff, 1: 0xff888888})
fixture(b"P3 1 1 1\n1 0 0", 1, 1, {0: red})
fixture(b"P5\n2 1\n255\n #", 2, 1, {0: 0xff202020, 1: 0xff232323})
fixture(b"P6\n1 1\n65535\n\0\0\xff\xff\0\0", 1, 1, {0: green})
fixture(b"P5 4097 1025 255\n" + (b"\0\xff"*2048+b"\xff")*1025, 4097, 1025,
        {0: 0xff808080, 2048: 0xffffffff, 2049*513-1: 0xffffffff}, step=2, mutate=0)
fixture(header(16384, 4096, 1, 0, 0) + chunk(b"IDAT", zlib.compress((b"\0" + b"\xff" * 2048) * 4096))
        + chunk(b"IEND", b""), 16384, 4096, {0: 0xffffffff, 2048*512-1: 0xffffffff}, step=8, mutate=0)
for w, h in [(16385, 1), (16384, 4097), (0xffffffff, 0xffffffff), (16384, 16384), (0, 1)]:
    fixture(header(w, h, 8, 0, 0) + chunk(b"IDAT", zlib.compress(b"\0\0")) + chunk(b"IEND", b""))
fixture(b"P6 99999999999999999999 1 1 1")
fixture(b"P2 1 1 1 2")
words(0)
subprocess.run([sys.argv[1]], input=stream, check=True, timeout=90)
