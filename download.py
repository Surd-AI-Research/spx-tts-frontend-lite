"""Download and validate SPX TTS Frontend Lite assets. Existing valid files work offline."""

import hashlib
import os
from pathlib import Path
from tempfile import NamedTemporaryFile

from huggingface_hub import hf_hub_download

ROOT = Path(__file__).resolve().parent
REPO = "SurdAI/spx-tts-mini"
ASSETS = {
    "assets/speech/english_lexicon.bin": "37af6c34baa334d52a179c3cc329d7c6d3053175a512ef9c75c9ba60c0a2c368",
    "assets/speech/english_nn.bin": "78f0b91a82a51b4b6b010c5aa85f621098007b898cd58a0b81eb71c9e7938827",
    "assets/lexicon.bin": "cb2b0160e7e653553b4601032aad4cecf20123874965911b4b6e496c4fabcef7",
    "assets/model.bin": "5069a28e1cc03c24662714133592b20220894e9273ee822e206440297ab60f59",
}


def matches(path, digest):
    return path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == digest


def fetch(relative, digest):
    target = ROOT / relative
    if matches(target, digest):
        return
    source = Path(hf_hub_download(REPO, target.name))
    target.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=target.parent, delete=False) as f:
        tmp = Path(f.name)
    try:
        tmp.write_bytes(source.read_bytes())
        if not matches(tmp, digest):
            raise ValueError(f"Checksum mismatch for {relative}")
        os.replace(tmp, target)
    finally:
        tmp.unlink(missing_ok=True)



if __name__ == "__main__":
    for path, digest in ASSETS.items():
        fetch(path, digest)
        print("Verified", path)
