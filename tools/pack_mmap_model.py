"""Expand G2PN0002 int4 matrices into signed int8 flash views on ESP32."""
import argparse
from pathlib import Path
import struct


def expand(src):
    if len(src) < 32 or src[:8] != b'G2PN0002':
        raise ValueError('Expected the G2PN0002 model')
    buckets, width, labels, bits = struct.unpack_from('<4I', src, 8)
    if not (0 < buckets <= 65536 and 0 < width <= 256 and 0 < labels <= 16384 and bits == 4):
        raise ValueError('Expected a 4-bit model with valid dimensions')
    cursor = 32

    def take(count):
        nonlocal cursor
        start = cursor
        cursor += count
        if cursor > len(src):
            raise ValueError('Truncated source model')
        return src[start:cursor]

    def skip_string():
        take(int.from_bytes(take(2), 'little'))

    for _ in range(labels):
        take(4)
        skip_string()
    for _ in range(int.from_bytes(take(4), 'little')):
        take(4)
        skip_string()
    for _ in range(int.from_bytes(take(4), 'little')):
        skip_string()
        take(3)
        skip_string()

    out = bytearray(src[:cursor])
    struct.pack_into('<I', out, 20, 8)
    # Each input byte stores two weights, low nibble first, with zero at 8.
    pairs = [bytes((((x & 15) - 8) & 255, ((x >> 4) - 8) & 255)) for x in range(256)]

    def matrix(rows, cols, bias):
        out.extend(take(rows * 4))  # Preserve the original scale bits.
        values = rows * cols
        for value in take((values + 1) // 2):
            out.extend(pairs[value])
        if values & 1:
            out.pop()
        if bias:
            out.extend(take(rows * 4))

    matrix(buckets, width, False)  # embeddings
    matrix(width, width, True)     # context
    matrix(labels, width, True)    # output
    matrix(buckets, width, False)  # character embeddings
    for _ in range(3):
        matrix(width, 3 * width, True)
    if cursor != len(src):
        raise ValueError('Unexpected trailing data in source model')
    return out


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('model', type=Path)
    parser.add_argument('destination', type=Path)
    options = parser.parse_args()
    options.destination.write_bytes(expand(options.model.read_bytes()))
