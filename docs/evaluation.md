# Evaluating SPX TTS Frontend Lite

[简体中文](evaluation.zh.md) · [Quick start](../README.md#quick-start)

Download the assets and build the frontend as described in the quick start. Run these commands from the repository root with Python 3.8 or later. The tests use only the standard library.

```sh
(cd build && ctest --output-on-failure)
python3 tests/check_desktop.py
python3 tests/check_unicode_units.py build/src/g2p-frontend
python3 tools/benchmark.py
```

All 32 device prompts and 74 fallback pronunciation cases passed. For 78 Unicode unit symbols, both languages produced the same output as the equivalent standard spelling. This checks consistency only. The 30 mixed-unit cases have explicit expected readings. All nine additional networking and measurement cases passed.

## Data sources

Selected [CPP](https://github.com/kakaobrain/g2pM) examples from Kyubyong Park and Seanie Lee were used for training and evaluation under [Apache 2.0](../NOTICE.md#apache-20). [CVTE-Poly](https://github.com/NewZsh/polyphone) provided additional Mandarin examples and revised CPP annotations. [SemiPPL](https://github.com/PaperMechanica/SemiPPL) was a separate research evaluation set. Obtain these datasets from their authors.

## CPP

Download `test.sent` and `test.lb` from [g2pM](https://github.com/kakaobrain/g2pM/tree/master/data) into the same folder. This repository does not include the test data.

```sh
python3 tools/benchmark.py --cpp-dir /path/to/data
```

The two `▁` markers identify the target character. The frontend receives the full sentence without the markers. Scoring checks only that character and requires an exact tone match. The spellings `u:` and `v` both represent ü. We used this test set during development, so these results do not measure performance on an independent holdout.

| File | SHA-256 |
| --- | --- |
| test.sent | c34e2073b0c7e468b92903b021a7d42bacc87f88ea6c06863e9fa5cdfd727cbe |
| test.lb | 1101ba8bb0842b4fe273690c4c1899cdaf656ee1d79ebba4fb8dc10fbcc598f8 |

## Frontend comparison

We ran these local comparisons on December 27, 2026. The commands above cover the included regression tests and the separately downloaded CPP data. We ran other tools in separate environments. SPX TTS Frontend Lite does not call those tools at inference time. Public examples informed rule and dictionary development. Use these scores to compare behavior on the listed examples. Bold values mark column leaders. Each dataset has equal weight in the mean, computed before rounding.

### Mandarin polyphones

We compare pinyin and tone for the target character only. Neutral tones 0 and 5 are equivalent, as are ü, `u:` and `v`. CVTE and CPP overlap. Deduplicating 20,747 records by sentence and target position leaves 11,812 unique positions. The two frontends differed on 28 records across 21 positions.

| Frontend or tool | Mean | CVTE (8,935) | CVTEh (376) | CPP (10,254) | SemiPPL (1,182) |
|---|---:|---:|---:|---:|---:|
| SPX TTS Frontend | **97.23%** | **99.04%** | **97.07%** | **98.73%** | **94.08%** |
| SPX TTS Frontend Lite | 96.55% | 98.98% | 94.95% | 98.68% | 93.57% |
| pypinyin + large_pinyin | 86.75% | 89.22% | 92.02% | 89.86% | 75.89% |
| cppinyin | 83.35% | 89.24% | 83.78% | 89.91% | 70.47% |
| cpp-pinyin | 80.73% | 90.15% | 65.69% | 90.59% | 76.48% |
| g2pW | 78.84% | 86.10% | 49.73% | 86.14% | 93.40% |
| pypinyin | 78.16% | 86.92% | 67.29% | 87.87% | 70.56% |
| g2pM | 67.97% | 96.56% | 24.20% | 97.31% | 53.81% |
| xpinyin | 55.65% | 77.27% | 20.21% | 78.40% | 46.70% |

We supplied complete sentences to g2pM 0.1.2.5, g2pW 0.1.2, pypinyin 0.55.0, pypinyin-dict 0.9.0 and both C++ implementations. We enabled simplified and traditional character conversion in g2pW. xpinyin 0.7.7 used single-character lookup. Empty outputs counted as errors.

### Mandarin text normalization

We standardized case, curly apostrophes, whitespace and common sentence endings. For Mandarin we also aligned Chinese and Western punctuation. An entire sentence must match one reference. This can penalize other valid readings. Both normalization tables use an explicit input language.

| Frontend or tool | Mean | PolyNorm (540) | WeText (157) | NeMo (367) |
|---|---:|---:|---:|---:|
| SPX TTS Frontend | **84.32%** | **79.07%** | 79.62% | 94.28% |
| SPX TTS Frontend Lite | **84.32%** | **79.07%** | 79.62% | 94.28% |
| WeTextProcessing | 78.33% | 53.33% | **97.45%** | 84.20% |
| LingTTS SDK | 73.32% | 52.22% | 85.99% | 81.74% |
| NeMo Text Processing | 62.01% | 38.89% | 47.13% | **100.00%** |
| WeText | 61.57% | 52.78% | 79.62% | 52.32% |

### English text normalization

| Frontend or tool | Mean | PolyNorm (540) | WeText (131) | NeMo (496) | Proteno (9,899) |
|---|---:|---:|---:|---:|---:|
| SPX TTS Frontend | **69.50%** | **79.26%** | 68.70% | 78.83% | **51.22%** |
| SPX TTS Frontend Lite | **69.50%** | **79.26%** | 68.70% | 78.83% | **51.22%** |
| NeMo Text Processing | 59.96% | 33.33% | 73.28% | **98.99%** | 34.24% |
| WeTextProcessing | 58.19% | 32.78% | **94.66%** | 73.59% | 31.74% |
| WeText | 50.23% | 29.63% | 77.86% | 60.48% | 32.95% |
| g2p-en (numbers only) | 23.52% | 12.78% | 32.06% | 25.00% | 24.23% |

SPX TTS Frontend and SPX TTS Frontend Lite agreed on all 12,130 sentences in each mode. Automatic language detection reduced the Mandarin mean from 84.32% to 82.50% and the English mean from 69.50% to 53.75%. Use `--normalize-zh` or `--normalize-en` when you know the language.

We compared WeTextProcessing 1.3.1, WeText 0.1.0, NeMo Text Processing 1.2.0, LingTTS SDK 0.3.0-rc1 and g2p-en 2.1.0. LingTTS SDK provided an additional offline comparison. We ran WeText and WeTextProcessing separately. Tools may share output conventions with datasets of the same name.

### English pronunciation

We evaluated 6,235 CMUdict words. Both accuracy columns require an exact match for the entire word, with or without stress. Phoneme error rate uses the edit distance to the closest reference with stress included. Lower is better.

| Frontend or tool | Word accuracy | Without stress | Phoneme error rate |
|---|---:|---:|---:|
| SPX TTS Frontend | **69.21%** | **73.49%** | **7.59%** |
| SPX TTS Frontend Lite | **69.21%** | **73.49%** | **7.59%** |
| g2p-en | 68.89% | 72.21% | 9.62% |
| Dizione | 68.08% | 72.57% | 7.82% |
| Misaki + eSpeak NG | 45.04% | 53.22% | 15.31% |
| eSpeak NG | 34.58% | 41.72% | 20.64% |

Both SPX variants used a fixed list of training stems. We called the spelling models in g2p-en and Dizione directly. For Misaki 0.9.4 we removed whole-word test entries and retained stems and the eSpeak NG fallback. Standalone eSpeak NG 1.52.0 used its default en-US dictionary. Accent, phoneme mapping, dictionary coverage and training overlap can affect these results.

### Asset size and latency

| Frontend | Mandarin model | All five files | 20,747 polyphone cases | 12,130 sentences with automatic language detection |
|---|---:|---:|---:|---:|
| SPX TTS Frontend | 569,118 bytes | 3,212,301 bytes | 841.60 ms | 145.67 ms |
| SPX TTS Frontend Lite | 483,214 bytes | 3,126,397 bytes | 575.86 ms | 146.39 ms |

The other four files had identical hashes in both builds. Sizes exclude executables, working memory and acoustic weights. We pinned both release builds to the same logical core on an Intel Core i9-14900K. After one warm-up, we alternated the builds for nine runs and report median times including startup and batch I/O. The normalization timing difference falls within observed variation. These timings cover only the frontend.
