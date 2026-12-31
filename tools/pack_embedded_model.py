"""Compress a native G2P model or lexicon for embedding on ESP32."""

import argparse
from pathlib import Path
import struct
import zlib

NATIVE_FORMATS = (b"G2PN0002", b"G2PD0001", b"G2PD0002", b"G2PD0003", b"G2PD0004")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("model", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    model = args.model.read_bytes()
    maximum = 8 * 1024 * 1024
    if model.startswith(b"G2PZ0001"):
        if len(model) < 13:
            parser.error("truncated embedded model")
        size, = struct.unpack_from("<I", model, 8)
        if not 32 <= size <= maximum:
            parser.error("invalid embedded model size")
        try:
            decoder = zlib.decompressobj()
            decoded = decoder.decompress(model[12:], size + 1)
        except zlib.error as error:
            parser.error(f"invalid embedded model: {error}")
        if len(decoded) != size or not decoder.eof or decoder.unused_data:
            parser.error("invalid embedded model payload")
        if not decoded.startswith(NATIVE_FORMATS):
            parser.error("invalid embedded model format")
        args.destination.write_bytes(model)
        return
    if not model.startswith(NATIVE_FORMATS) or not 32 <= len(model) <= maximum:
        parser.error("expected a native CNN model or lexicon between 32 bytes and 8 MiB")
    args.destination.write_bytes(struct.pack("<8sI", b"G2PZ0001", len(model)) + zlib.compress(model, level=9))


if __name__ == "__main__":
    main()
