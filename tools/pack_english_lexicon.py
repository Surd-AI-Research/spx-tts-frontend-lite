"""Pack pronunciation bytes in an existing SPX English lexicon for embedding."""

import argparse
from collections import Counter
from pathlib import Path
import struct
import zlib


BLOCK_SIZE = 16
PHONE_TABLE_SIZE = 62
NATIVE_HEADERS = (b"M8EN0001", b"M8EN0002", b"M8EN0003")


def pack_codes(codes, table):
    data = bytearray()
    buffer = bits = 0
    for code in codes:
        if code in table:
            buffer |= table[code] << bits
            bits += 6
        else:
            buffer |= (63 | (code << 6)) << bits
            bits += 14
        while bits >= 8:
            data.append(buffer & 255)
            buffer >>= 8
            bits -= 8
    if bits:
        data.append(buffer)
    return bytes(data)


def front_coded(raw, rows, blocks, tail):
    """Front-code pronunciations within the existing 16-word spelling blocks."""
    payload, offsets = bytearray(), []
    previous = b""
    for index, (spelling, codes) in enumerate(rows):
        if index % BLOCK_SIZE == 0:
            offsets.append(len(payload))
            previous = b""
        shared = 0
        while shared < min(15, len(previous), len(codes)) and previous[shared] == codes[shared]:
            shared += 1
        suffix = len(codes) - shared
        payload.extend(spelling)
        payload.append((shared << 4) | min(suffix, 15))
        if suffix >= 15:
            payload.append(suffix)
        payload.extend(codes[shared:])
        previous = codes
    return b"M8EF" + raw[4:16] + struct.pack(f"<{blocks}I", *offsets) + payload + tail


def pack_lexicon(raw, legacy=False):
    if len(raw) < 16 or raw[:8] not in NATIVE_HEADERS:
        raise ValueError("expected a native SPX English lexicon")
    entries, blocks = struct.unpack_from("<II", raw, 8)
    body = 16 + blocks * 4
    if not entries or blocks != (entries + BLOCK_SIZE - 1) // BLOCK_SIZE or body >= len(raw):
        raise ValueError("invalid English lexicon index")
    rows = []
    pos = body
    for index in range(entries):
        start = pos
        if index % BLOCK_SIZE == 0:
            offset, = struct.unpack_from("<I", raw, 16 + (index // BLOCK_SIZE) * 4)
            if offset != start - body:
                raise ValueError("invalid English lexicon block offset")
        if pos >= len(raw):
            raise ValueError("truncated English lexicon")
        suffix = raw[pos] & 15
        pos += 1
        if suffix == 15:
            if pos >= len(raw):
                raise ValueError("truncated English spelling length")
            suffix = raw[pos]
            pos += 1
        pos += suffix
        if pos >= len(raw):
            raise ValueError("truncated English spelling")
        length = raw[pos]
        end = pos + 1 + length
        if end > len(raw):
            raise ValueError("truncated English pronunciation")
        if length >= 128:
            return raw
        rows.append((raw[start:pos], raw[pos + 1:end]))
        pos = end
    tail = raw[pos:]
    counts = Counter(code for _, codes in rows for code in codes)
    common = sorted(counts, key=lambda code: (-counts[code], code))[:PHONE_TABLE_SIZE]
    table = {code: number for number, code in enumerate(common, 1)}
    phone_table = bytes(common).ljust(PHONE_TABLE_SIZE, b"\0")
    offsets, payload = [], bytearray()
    for index, (spelling, codes) in enumerate(rows):
        if index % BLOCK_SIZE == 0:
            offsets.append(len(payload))
        payload.extend(spelling)
        packed = pack_codes(codes, table)
        if len(packed) < len(codes):
            payload.append(128 | len(packed))
            payload.extend(packed)
        else:
            payload.append(len(codes))
            payload.extend(codes)
    packed = b"M8EP" + raw[4:16] + phone_table + struct.pack(f"<{blocks}I", *offsets) + payload + tail
    best = min(raw, packed, key=len)
    if legacy:
        return best
    return min(best, front_coded(raw, rows, blocks, tail), key=len)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("lexicon", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--legacy", action="store_true", help="Use the M8EP six-bit encoding for older readers")
    parser.add_argument("--deflate", action="store_true", help="Inflate the packed lexicon in PSRAM at runtime")
    args = parser.parse_args()
    try:
        data = pack_lexicon(args.lexicon.read_bytes(), args.legacy)
        if args.deflate:
            data = struct.pack("<I", len(data)) + zlib.compress(data, 9)
        args.destination.write_bytes(data)
    except ValueError as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
