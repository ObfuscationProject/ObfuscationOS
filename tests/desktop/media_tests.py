"""Audio vectors for media_tests.c.

Small encoders here build exact streams from the specifications. media_samples.py adds short streams of a known
signal from real encoders, whose features these leave out: short blocks, joint stereo, the large code books.
"""
import base64
import math
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile

import media_samples

rng = random.Random(49)
script = []
ppm = b"P3 1 1 1\n1 0 0"
picture = struct.pack(">8I", 3, 0, 0, 1, 1, 24, 0, len(ppm)) + ppm


def crc(data, width, polynomial):
    value = 0
    for x in data:
        value ^= x << (width - 8)
        for _ in range(8):
            value = ((value << 1) ^ (polynomial if value >> (width - 1) else 0)) % (1 << width)
    return value.to_bytes(width // 8, "big")


def repair_flac(data, damaged):
    """Give damaged frames valid checksums, so that the subframe parser sees them."""
    starts = [at for at in range(42, len(data) - 6) if data[at:at + 2] == b"\xff\xf8"]
    for start, end in zip(starts, starts[1:] + [len(data)]):
        damaged[start:start + 2] = data[start:start + 2]
        code = damaged[start + 2]
        size = 5 + {6: 1, 7: 2}.get(code >> 4, 0) + {12: 1, 13: 2, 14: 2}.get(code & 15, 0)
        if damaged[start + 4] < 128 and start + size + 3 <= end <= len(damaged):
            damaged[start + size] = crc(damaged[start:start + size], 8, 7)[0]
            damaged[end - 2:end] = crc(damaged[start:end - 2], 16, 0x8005)


def fixture(name, data, rate, expected, tolerance=0, errors=0, tags=False, mutate=False, played=(), stereo=False):
    """Expected holds the left channel, or with stereo both interleaved. 65536 accepts any sample."""
    (work / name).write_bytes(data)
    script.append(f"{name} {rate} {len(expected) >> stereo} {tolerance} {errors} {tags+2*stereo} {len(played)}")
    script.append(" ".join(map(str, [*expected, *played])))
    if not mutate:
        return
    for i in range(160):
        damaged = bytearray(data)
        for _ in range(1 + i % 4):
            damaged[rng.randrange(len(data))] ^= 1 << rng.randrange(8)
        if i % 4 == 0:
            del damaged[rng.randrange(len(data)):]
        if data[:4] == b"OggS" and i % 2:
            # Keep the page checksum valid to reach setup and residue parsing.
            for start in range(len(data)):
                if data.startswith(b"OggS", start):
                    end = data.find(b"OggS", start + 4)
                    damaged[start+22:start+26] = bytes(4)
                    damaged[start+22:start+26] = crc(damaged[start:end if end >= 0 else None], 32, 0x04c11db7)[::-1]
        if data[:4] == b"fLaC" and i % 2:
            repair_flac(data, damaged)
        filename = f"x{name}{i}"
        (work / filename).write_bytes(damaged)
        script.append(filename)


def wave(rate, width, fmt, raw):
    return (b"RIFF" + struct.pack("<I", len(raw)+36) + b"WAVEfmt " +
            struct.pack("<IHHIIHH", 16, fmt, 1, rate, rate*width, width, width*8) +
            b"data" + struct.pack("<I", len(raw)) + raw)


def wavs():
    def chunk(name, data):
        return name + struct.pack("<I", len(data)) + data + bytes(len(data) % 2)

    pcm = wave(48000, 2, 1, bytes(64))
    info = b"INFO" + chunk(b"INAM", "曲\u202e目\nA\u2066B".encode() + b"\x00forged")
    info += chunk(b"IART", b"artist\xed\xa0\x80") + chunk(b"IPRD", "乐".encode() * 128)
    info += b"INAM\xff\xff\xff\xff"
    fixture("labels", chunk(b"RIFF", pcm[8:] + chunk(b"LIST", info)), 48000, [0]*32)
    for width in range(1, 9):
        scale = 1 << (width*8-1)
        # A double rounds the full scale of the wide samples up, out of range.
        sine = [min(scale-1, round((scale-1)*math.sin(math.tau*i/64))) for i in range(128)]
        raw = b"".join(((x + (128 if width == 1 else 0)) % (scale*2)).to_bytes(width, "little") for x in sine)
        fixture(f"pcm{width}", wave(44100, width, 1, raw), 44100,
                [(x*32768)//scale for x in sine], mutate=width == 3)
    for fmt, width in (("f", 4), ("d", 8)):
        raw = struct.pack("<8"+fmt, -2, -1, -.25, .25, 1, 1.5, float("inf"), float("nan"))
        fixture(f"float{width}", wave(48000, width, 3, raw), 48000,
                [-32768, -32768, -8192, 8192, 32767, 32767, 0, 0])
    # A header with a length past the end of the file, as a cut recording has.
    fixture("cut", wave(8000, 2, 1, struct.pack("<9h", *range(9)))[:-5], 8000, list(range(6)))
    # The converter keeps a tone in the pass band and removes one above the device's band.
    for hz, tone in ((22050, 1000), (44100, 997), (44100, 15000), (44056, 3000), (96000, 12000), (96000, 30000)):
        def sine(rate, count, level):
            return [round(level*math.sin(math.tau*tone*i/rate)) for i in range(count)]
        source = sine(hz, 2000, 20000)
        played = sine(48000, -(-2000*48000//hz), 20000 if tone < 24000 else 0)
        played[:60] = played[-60:] = [65536]*60
        fixture(f"rate{hz}-{tone}", wave(hz, 2, 1, struct.pack("<2000h", *source)), hz, source, played=played)


def comments(art=False):
    tags = [b"TITLE=Tone", b"ARTIST=Lab", b"ALBUM=Test"]
    if art:
        tags.append(b"METADATA_BLOCK_PICTURE=" + base64.b64encode(picture))
    return struct.pack("<II", 0, len(tags))+b"".join(struct.pack("<I", len(t)) + t for t in tags)


def flac():
    def metadata(kind, body):
        return bytes([kind])+len(body).to_bytes(3, "big")+body

    def frame(i, samples):
        header = bytes([255, 248, 96, 8, i, len(samples)-1])
        body = header + crc(header, 8, 7) + b"\2" + struct.pack(">64h", *samples)
        return body + crc(body, 16, 0x8005)

    sine = [round(23000*math.sin(math.tau*i/64)) for i in range(64)]
    info = struct.pack(">HH6xQ16x", 64, 64, (48000 << 44) | (15 << 36) | 384)
    prefix = b"fLaC"+metadata(0, info)+metadata(4, comments())+metadata(134, picture)
    blocks = [frame(i, sine) for i in range(6)]
    fixture("flac", prefix+b"".join(blocks), 48000, sine*6, tags=True, mutate=True)
    hostile = struct.pack("<II", 0, 0xffffffff) + struct.pack("<I", 0xffffffff)
    fixture("badcomment", b"fLaC" + metadata(0, info) + metadata(132, hostile) + b"".join(blocks),
            48000, sine*6)
    blocks[1] = blocks[1][:-1]+bytes([blocks[1][-1] ^ 1])
    fixture("recovery", prefix+b"".join(blocks), 48000, sine+[0]*64+sine*4, errors=1)


def id3():
    def field(name, data):
        return name+struct.pack(">Ixx", len(data))+data

    payload = field(b"TIT2", b"\1\xff\xfe"+"Tone".encode("utf-16le"))
    payload += field(b"TPE1", b"\0Lab")+field(b"APIC", b"\0image/ppm\0\3\0"+ppm)
    return b"ID3\3\0\0"+len(payload).to_bytes(4, "big")+payload


def layer3():
    # One nonzero spectral line, long window, one pair in codebook 1.
    window = [0, -29, 213, -459, 2037, -5153, 6574, -37489, 75038, 37489, 6574, 5153, 2037, 459, 213, 29]
    signals = [math.sin(math.pi*(2*t+1)/72)*math.cos(math.pi*(2*t+19)/72)/8 for t in range(36)]
    for version, header, rate, size in ((1, "fffb94c0", 48000, 384), (2, "fff384c0", 24000, 192),
                                       (25, "ffe384c0", 12000, 384)):
        def frame(nonzero):
            side = ("0"*18 if version == 1 else "0"*9)
            side += ("00000000001100000000111000110" if nonzero else "0"*29)
            side += "0"*(5 if version == 1 else 10)+"00001"+"0"*17+"0"*(3 if version == 1 else 2)
            if version == 1:
                side += "0"*59
            assert len(side) == (136 if version == 1 else 72)
            payload = int(side+("01000000" if nonzero else "00000000"), 2).to_bytes(len(side)//8+1, "big")
            return (bytes.fromhex(header)+payload).ljust(size, b"\0")

        samples = 1152 if version == 1 else 576
        data = frame(True)+frame(False)*2
        expected = [65536]*(3*samples)
        for t in range(51):
            y = sum(signals[t-i]*math.cos(math.pi*(16+32*(i % 2))/64)*d/2
                    for i, d in enumerate(window) if 0 <= t-i < 36)
            expected[t*32] = round(y)
        v1 = b"TAG"+bytes(60)+b"Test"+bytes(61)
        fixture(f"mp{version}", id3()+data+v1, rate, expected, 2, tags=True, mutate=version == 1)
        if version == 1:
            # Oversized frame and extended header lengths may not reach the next frame.
            for i, tag in enumerate((b"ID3\3\0\0\0\0\0\x0aTIT2" + b"\xff"*4 + bytes(2),
                                     b"ID3\4\0\x40\0\0\0\4" + b"\xff"*4)):
                fixture(f"badid{i}", tag + data, rate, expected, 2)
            # Intensity position 3 gives each side half, with or without the middle and side bit.
            half = [x if x == 65536 else round(x/2) for x in expected]
            left = "000000000011"+"000000001"+"11000110"+"00000"+"00001"+"0"*20
            right = f"{33:012b}"+"0"*17+"0100"+"0"*26
            body = int("0"*20+left+right+"0"*118+"010"+"011"*11+"0000", 2).to_bytes(37, "big")
            for mode in (b"\x50", b"\x70"):
                first = (b"\xff\xfb\x94"+mode+body).ljust(size, b"\0")
                empty = (b"\xff\xfb\x94"+mode).ljust(size, b"\0")
                fixture(f"intensity{mode[0]}", first+empty*2, rate, half, 2)
            info = bytearray(frame(False))
            info[21:33] = b"Info"+struct.pack(">II", 1, 3)
            info[33:37] = b"LAME"
            info[54:57] = ((17 << 12)+600).to_bytes(3, "big")
            fixture("trim", info+data, rate, expected[546:-71], 2)
            broken = bytearray(frame(False))
            broken[4] = 255
            fixture("reservoir", frame(False)+broken+frame(False), rate, [0]*(3*samples), errors=1)


def pack(*fields):
    bits = "".join(f"{v:0{n}b}"[::-1] for v, n in fields)
    return int(bits[::-1], 2).to_bytes((len(bits)+7)//8, "little")


def vorbis(floor):
    def page(i, flags, end, *packets):
        head = b"OggS"+struct.pack("<BBQIIIB", 0, flags, end, 7, i, 0, len(packets))
        body = head+bytes(map(len, packets))+b"".join(packets)
        return body[:22]+crc(body, 32, 0x04c11db7)[::-1]+body[26:]

    ident = b"\1vorbis"+struct.pack("<IBI12xBB", 0, 1, 48000, 102, 1)
    comment = b"\3vorbis"+comments(True)+b"\1"
    # A two-symbol book. Every codeword in the packet is zero, returning 1/4.
    book = [(0x564342, 24), (1, 16), (2, 24), (0, 2), (0, 10), (2, 4),
            ((766 << 21)+(1 << 20), 32), (0, 32), (0, 5), (0, 2)]
    floor_data = ([(1, 16), (0, 5), (0, 2), (5, 4)] if floor else
                  [(0, 16), (1, 8), (48000, 16), (64, 16), (4, 6), (0, 8), (0, 4), (0, 8)])
    residue = [(1, 16), (0, 24), (1, 24), (0, 24), (0, 6), (0, 8), (1, 4), (0, 8)]
    setup = b"\5vorbis"+pack((0, 8), *book, (0, 28), *floor_data, (0, 6), *residue,
                              (0, 50), (0, 47), (1, 1))
    prefix = page(0, 2, 0, ident)+page(1, 0, 0, comment, setup)
    packet = pack((0, 1), (131071, 17), (0, 2)) if floor else pack((0, 1), (8, 4), (0, 4))
    data = prefix+page(2, 0, 32, packet, packet)+page(3, 0, 64, packet)+page(4, 4, 83, packet)
    block = [8192*math.cos(math.pi*(i+16.5)/64)*math.sin(math.pi/2*math.sin(math.pi*(i+.5)/64)**2)
             for i in range(64)]
    out = [round(block[j]+block[j+32]) for j in range(32)]
    fixture("vorbis" if floor else "lsp", data, 48000, (out*3)[:83], 3, tags=True, mutate=floor)
    if floor:
        damaged = bytearray(data)
        damaged[-len(page(4, 4, 83, packet))-1] ^= 4
        fixture("hole", damaged, 48000, out+[0]*51, 3, errors=1)


def tone(rate, count):
    """A quiet tone, then after 0.1 s two loud decaying ones, one on each side."""
    result = []
    for i in range(count):
        t = i/rate
        burst = math.exp(-12*(t-.1)) if t >= .1 else 0
        quiet = 1500*math.sin(math.tau*440*t)
        result.append(round(quiet+11000*burst*math.sin(math.tau*1760*(t-.1))))
        result.append(round(quiet+7000*burst*math.sin(math.tau*2637*(t-.1))))
    return result


def encoded():
    for name, text, rate, count, tolerance in (("joint", media_samples.JOINT, 44100, 10080, 700),
                                               ("low", media_samples.LOW, 24000, 5760, 900),
                                               ("real", media_samples.VORBIS, 22050, 5040, 1400)):
        fixture(name, base64.b85decode(text), rate, tone(rate, count), tolerance, mutate=True, stereo=True)


with tempfile.TemporaryDirectory() as directory:
    work = Path(directory)
    wavs()
    flac()
    layer3()
    vorbis(True)
    vorbis(False)
    encoded()
    subprocess.run([Path(sys.argv[1]).resolve()], cwd=work, input="\n".join(script)+"\n", text=True, check=True, timeout=60)
