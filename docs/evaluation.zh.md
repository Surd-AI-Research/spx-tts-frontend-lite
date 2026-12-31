# 复现 SPX TTS Frontend Lite 评测

[English](evaluation.md) · [中文首页](../README.zh.md)

在仓库根目录，按前端说明下载资源并构建后执行。Python 3.8+，仅用标准库。

```sh
(cd build && ctest --output-on-failure)
python3 tests/check_desktop.py
python3 tests/check_unicode_units.py build/src/g2p-frontend
python3 tools/benchmark.py
```

设备提示语 32/32，回退读音样例 74/74。另有 78 个 Unicode 单位符号在中英文中与对应的标准写法一致。一致性测试只比较两种写法，30 条混合单位测试另有预期读法。另测的 9 条网络和计量读法全部通过。

## 数据来源

训练和评测使用了 Kyubyong Park 和 Seanie Lee 的部分 [CPP](https://github.com/kakaobrain/g2pM) 样例，适用 [Apache 2.0](../NOTICE.md#apache-20)。[CVTE-Poly](https://github.com/NewZsh/polyphone) 提供额外的中文样例和修订后的 CPP 标注。[SemiPPL](https://github.com/PaperMechanica/SemiPPL) 用于独立研究评测。数据集请从原作者处获取。

## CPP

从 [g2pM](https://github.com/kakaobrain/g2pM/tree/master/data) 单独取得 test.sent 和 test.lb，放入同一目录。数据不随包提供。

```sh
python3 tools/benchmark.py --cpp-dir /path/to/data
```

按两个 ▁ 标记定位目标字，移除标记后整句输入。声调数字必须相同，ü 的 u: 和 v 两种拼写视为相同。只统计指定字。开发中使用过该测试集，不能据此推断独立盲测成绩。

| 文件 | SHA-256 |
| --- | --- |
| test.sent | c34e2073b0c7e468b92903b021a7d42bacc87f88ea6c06863e9fa5cdfd727cbe |
| test.lb | 1101ba8bb0842b4fe273690c4c1899cdaf656ee1d79ebba4fb8dc10fbcc598f8 |

## 前端对比

下表是 2026 年 12 月 27 日的本机实测。上面的命令只运行仓内回归和另行下载的 CPP。跨工具对比在独立环境运行，第三方前端不参与 SPX TTS Frontend Lite 推理。公开样例曾用于规则与词典开发，分数仅用于定位差异。各列加粗标出最佳值。各项等权平均使用未四舍五入的分数。

### 中文多音字

只比目标字的拼音和声调，轻声 0 与 5 等价，ü、u: 和 v 视为同一写法。CVTE 与 CPP 有重叠，20,747 条记录按原句和目标位置去重后共 11,812 处。两版在 28 条记录上的读音不同，对应 21 个不同位置。

| 前端 / 工具 | 等权平均 | CVTE (8,935) | CVTEh (376) | CPP (10,254) | SemiPPL (1,182) |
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

g2pM 0.1.2.5、g2pW 0.1.2、pypinyin 0.55.0、pypinyin-dict 0.9.0 和两种 C++ 实现均按句输入，g2pW 启用简繁转换。xpinyin 0.7.7 只按单字查表。空输出计错。

### 中文文本归一化

统一大小写、弯撇号、空白和常用句尾标点，中文同时统一中英文标点。整句与任一参考读法相同即命中。其他合理读法也可能被判错。两种语言的表格均指定输入语言。

| 前端 / 工具 | 等权平均 | PolyNorm (540) | WeText (157) | NeMo (367) |
|---|---:|---:|---:|---:|
| SPX TTS Frontend | **84.32%** | **79.07%** | 79.62% | 94.28% |
| SPX TTS Frontend Lite | **84.32%** | **79.07%** | 79.62% | 94.28% |
| WeTextProcessing | 78.33% | 53.33% | **97.45%** | 84.20% |
| LingTTS SDK | 73.32% | 52.22% | 85.99% | 81.74% |
| NeMo Text Processing | 62.01% | 38.89% | 47.13% | **100.00%** |
| WeText | 61.57% | 52.78% | 79.62% | 52.32% |

### 英文文本归一化

| 前端 / 工具 | 等权平均 | PolyNorm (540) | WeText (131) | NeMo (496) | Proteno (9,899) |
|---|---:|---:|---:|---:|---:|
| SPX TTS Frontend | **69.50%** | **79.26%** | 68.70% | 78.83% | **51.22%** |
| SPX TTS Frontend Lite | **69.50%** | **79.26%** | 68.70% | 78.83% | **51.22%** |
| NeMo Text Processing | 59.96% | 33.33% | 73.28% | **98.99%** | 34.24% |
| WeTextProcessing | 58.19% | 32.78% | **94.66%** | 73.59% | 31.74% |
| WeText | 50.23% | 29.63% | 77.86% | 60.48% | 32.95% |
| g2p-en（只展开数字） | 23.52% | 12.78% | 32.06% | 25.00% | 24.23% |

SPX TTS Frontend 与 SPX TTS Frontend Lite 在指定和自动两种模式下各有 12,130 条结果逐句一致。改用自动识别，中文等权平均从 84.32% 降到 82.50%，英文从 69.50% 降到 53.75%。语言已知时可使用 `--normalize-zh` 或 `--normalize-en`。

对照工具为 WeTextProcessing 1.3.1、WeText 0.1.0、NeMo Text Processing 1.2.0、LingTTS SDK 0.3.0-rc1 和 g2p-en 2.1.0。LingTTS SDK 是额外的离线对照。WeText 与 WeTextProcessing 分开运行。工具和同名测试集可能使用相同的输出规范。

### 英文发音

CMUdict 测试词 6,235 个。含重音与忽略重音两列均需整词命中。音素错误率按带重音音素与最近参考的编辑距离计算，越低越好。

| 前端 / 工具 | 整词准确率 | 忽略重音 | 音素错误率 |
|---|---:|---:|---:|
| SPX TTS Frontend | **69.21%** | **73.49%** | **7.59%** |
| SPX TTS Frontend Lite | **69.21%** | **73.49%** | **7.59%** |
| g2p-en | 68.89% | 72.21% | 9.62% |
| Dizione | 68.08% | 72.57% | 7.82% |
| Misaki + eSpeak NG | 45.04% | 53.22% | 15.31% |
| eSpeak NG | 34.58% | 41.72% | 20.64% |

两版均采用固定训练词根表。g2p-en 和 Dizione 直接调用拼写模型。Misaki 0.9.4 移除测试词的整词词条，保留词根和 eSpeak NG 回退。eSpeak NG 1.52.0 单独运行时使用 en-US 默认词典。口音、音素转换、词典覆盖和训练语料交集会影响对比。

### 资源与耗时

| 前端 | 中文模型 | 全部五个文件 | 多音字 20,747 条 | 自动归一化 12,130 句 |
|---|---:|---:|---:|---:|
| SPX TTS Frontend | 569,118 字节 | 3,212,301 字节 | 841.60 ms | 145.67 ms |
| SPX TTS Frontend Lite | 483,214 字节 | 3,126,397 字节 | 575.86 ms | 146.39 ms |

两版其余四个文件哈希相同。体积不含可执行程序、运行内存和声学权重。Intel Core i9-14900K 固定同一逻辑核心，Release 构建，预热一次后交替跑九次取中位数，计入启动与批量输入输出。归一化耗时差在运行波动范围内。该结果不能换算成整机语音合成速度。
