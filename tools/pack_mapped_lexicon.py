"""Repack a reviewed Mandarin lexicon for direct substring lookup in flash."""
import argparse
from pathlib import Path
import struct
import zlib


def pack(data):
    if data.startswith(b"G2PZ0001"):
        size, = struct.unpack_from("<I", data, 8)
        data = zlib.decompress(data[12:])
        if len(data) != size:
            raise ValueError("Bad compressed lexicon length")
    magic, threshold, count, syllables = struct.unpack_from("<8sfIH", data)
    if (magic != b"G2PD0004" or not 0 <= threshold <= 1.02 or
            not 0 < count <= 150000 or not 0 < syllables <= 1024):
        raise ValueError("Expected a reviewed G2PD0004 lexicon")
    start = 18
    for _ in range(syllables):
        size, = struct.unpack_from("<H", data, start)
        start += 2 + size
    cursor = start + 4 * count
    rows = []
    targets = set()
    previous = ()
    for i in range(count):
        prefix, suffix = divmod(data[start + i], 16)
        pos, reading = struct.unpack_from("<BH", data, start + count + 3 * i)
        word = previous[:prefix] + struct.unpack_from("<%dH" % suffix, data, cursor)
        cursor += 2 * suffix
        at = pos & 127
        if (prefix > len(previous) or not 2 <= len(word) <= 10 or
                at >= len(word) or reading >= syllables or
                any(not 0x3400 <= cp <= 0x9fff for cp in word) or
                (rows and rows[-1][:2] >= (word, at))):
            raise ValueError(f"Invalid or out-of-order lexicon entry {i}")
        targets.add(word[at])
        rows.append((word, at, reading, bool(pos & 128)))
        previous = word
    if cursor != len(data):
        raise ValueError("Unexpected trailing bytes")

    # Any phrase occurring inside a longer one can reuse its UTF-16 slice.
    pool, offsets = [], {}
    for word in sorted({r[0] for r in rows}, key=lambda w: (-len(w), w)):
        if word in offsets:
            continue
        for i in range(len(word) - 1):
            for j in range(i + 2, len(word) + 1):
                offsets[word[i:j]] = len(pool) + i
        pool.extend(word)
    if len(pool) >= 1 << 20:
        raise ValueError("Mandarin phrase pool exceeds its 20-bit address space")
    # Header, sorted fallback candidates, syllables, five-byte records, UTF-16BE.
    # Big endian permits bytewise comparison even for unaligned flash views.
    out = bytearray(struct.pack("<8sfIHHII", b"SPXL0001", threshold, count,
                                syllables, len(targets), 28 + 2 * len(targets) + start - 18, len(pool)))
    out += struct.pack("<%dH" % len(targets), *sorted(targets))
    out += data[18:start]
    for word, at, reading, reviewed in rows:
        out += (offsets[word] | len(word) << 20).to_bytes(3, "little")
        out += struct.pack("<H", reading | at << 10 | reviewed << 14)
    out += struct.pack(">%dH" % len(pool), *pool)
    return out


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    result = pack(args.source.read_bytes())
    args.destination.write_bytes(result)
    print(f"Flash-mapped Mandarin lexicon: {len(result)} bytes")
