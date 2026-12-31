# SPX TTS Frontend Lite

[简体中文](README.zh.md) · [Evaluation](docs/evaluation.md) · [Notices](NOTICE.md)

**Does `20m` mean metres or minutes?** SPX TTS Frontend Lite uses the surrounding text to choose the pronunciation.

This offline C++17 frontend normalizes Mandarin and English text, resolves Mandarin polyphones and emits phone IDs for SPX TTS. Audio generation requires a separate synthesizer. The 64-channel INT4 Mandarin model occupies 483,214 bytes. All runtime assets together occupy about 3.0 MiB.

| Input | Reading |
|---|---|
| 距离20m。 | 距离二十米 (20 metres) |
| 设置闹钟20m。 | 设置闹钟二十分钟 (20 minutes) |
| 请重新连接蓝牙。 | 重 is pronounced *chóng* in 重新 |
| Hello，明天见。 | English and Mandarin in separate clauses |

## Quick start

Build with CMake 3.15+ and a C++17 compiler. Only the download step uses Python. The [assets](https://huggingface.co/SurdAI/spx-tts-mini) are public. The downloader checks their SHA-256 hashes.

```sh
python -m pip install 'huggingface_hub>=0.34,<2'
python download.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
printf '距离20m。\n设置闹钟20m。\n' | ./build/src/g2p-frontend --normalize
echo '请重新连接蓝牙。' | ./build/src/g2p assets/model.bin --dict assets/lexicon.bin
echo 'Hello，明天见。' | ./build/src/g2p-frontend assets
```

The last command emits one clause per line with a pause marker followed by phone ID and stress or tone pairs. Other synthesizers may require a vocabulary adapter.

## Evaluation

| Frontend | CPP | Mandarin normalization | English normalization | English with stress | All assets |
|---|---:|---:|---:|---:|---:|
| SPX TTS Frontend | **98.73%** | 84.32% | 69.50% | 69.21% | 3.212 MB |
| SPX TTS Frontend Lite | 98.68% | 84.32% | 69.50% | 69.21% | **3.126 MB** |

Normalization scores are equal-weight means across three Mandarin and four English sets with language specified. Both frontends agreed on all 12,130 inputs. English word accuracy includes stress on 6,235 CMUdict test words.

SPX TTS Frontend Lite scored 10,119/10,254 target characters after spelling normalization. This set was used during development. See [evaluation](docs/evaluation.md) for reproduction and limitations.

The regression suite also checks 32 device prompts and 30 mixed-unit sentences. See the [full benchmark tables](docs/evaluation.md#frontend-comparison) for per-dataset scores and automatic language detection.

## Use with SPX TTS Mini

[SPX TTS Mini](https://github.com/Surd-AI-Research/spx-tts-mini) pins this repository as its `spx_tts_frontend` submodule. The desktop adapter adds `--desktop` to avoid the short chunks used for low-latency device streaming. Both modes use the same normalization, pronunciation models and dictionaries. No Python speech frontend is needed at runtime.

## License and commercial inquiries

SurdAI’s contributions are available under the [PolyForm Noncommercial License 1.0.0](LICENSE). [Third-party materials and separately licensed files](NOTICE.md) retain their own terms.

For commercial licensing and partnerships, email [contact@surdai.com](mailto:contact@surdai.com).
