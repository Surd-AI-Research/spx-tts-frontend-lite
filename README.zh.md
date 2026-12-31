# SPX TTS Frontend Lite

[English](README.md) · [评测复现](docs/evaluation.zh.md) · [第三方声明](NOTICE.md)

**同样写作 `20m`，导航读「二十米」，闹钟读「二十分钟」。**

给离线语音设备用的 C++17 中英双语前端。输入一行文字，得到可朗读的文本、带声调的拼音，或 SPX TTS 使用的音素序列。生成声音还需要单独的语音合成模型。

| 你写下的文字 | 前端怎么处理 |
| --- | --- |
| 距离20m。 | 距离**二十米** |
| 设置闹钟20m。 | 设置闹钟**二十分钟** |
| 请重新连接蓝牙。 | 「重」读 **chóng** |
| Hello，明天见。 | 按逗号分成两段，分别输出英文和中文音素 |

## 一分钟跑起来

编译需要 CMake 3.15+ 和 C++17 编译器。下载阶段使用 Python，推理完全离线。[资源文件](https://huggingface.co/SurdAI/spx-tts-mini)可直接下载，下载脚本会校验 SHA-256。

```sh
python -m pip install 'huggingface_hub>=0.34,<2'
python download.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
printf '距离20m。\n设置闹钟20m。\n' | ./build/src/g2p-frontend --normalize
```

```text
距离二十米 .
设置闹钟二十分钟 .
```

### 检查多音字

```sh
echo '请重新连接蓝牙。' | ./build/src/g2p assets/model.bin --dict assets/lexicon.bin
# qing3 chong2 xin1 lian2 jie1 lan2 ya2 。
```

### 输出音素

```sh
echo 'Hello，明天见。' | ./build/src/g2p-frontend assets
```

每行代表一个分句。开头的 `comma` 或 `sentence` 标记停顿类型，后面是 `音素ID:重音或声调编码`。请配套使用 [音素表](assets/speech/phones.txt)，其他声学模型需要转换映射。

## SPX TTS Frontend Lite 小在哪里

与 SPX TTS Frontend 相比，SPX TTS Frontend Lite 将中文多音字网络从 80 通道缩至 64 通道，保留 INT4 权重、上下文单位消歧和中英混读。中文模型文件从 569,118 降到 **483,214 字节**。含中英文词典、英文网络等资源，整个 assets 目录约 **3.0 MiB**，运行内存另计。

| 前端 | CPP 多音字 | 中文归一化 | 英文归一化 | 英文整词含重音 | 全部资源 |
|---|---:|---:|---:|---:|---:|
| SPX TTS Frontend | **98.73%** | 84.32% | 69.50% | 69.21% | 3.212 MB |
| SPX TTS Frontend Lite | 98.68% | 84.32% | 69.50% | 69.21% | **3.126 MB** |

中文和英文归一化均指定语言，分别对三组、四组测试集取等权平均。两版在 12,130 句上的输出逐句一致。英文发音使用 6,235 个 CMUdict 测试词。[查看逐项结果、对照工具和自动识别模式](docs/evaluation.zh.md#前端对比)。

| 本地评测 | 结果 | 衡量什么 |
| --- | ---: | --- |
| CPP 中文多音字 | **98.68%** | 10,254 个目标字中读对 10,119 个 |
| 设备提示语 | 32 / 32 | 指定字的拼音和声调 |
| 中英单位 | 30 / 30 | 规范化结果与预期完全一致 |

例如「门锁长了一层锈」读 zhǎng，「电缆太长了」读 cháng。以上数据在开发中使用过，不能推算未知场景的整句正确率。

## 配合 SPX TTS Mini

[SPX TTS Mini](https://github.com/Surd-AI-Research/spx-tts-mini) 通过 `spx_tts_frontend` 子模块固定本仓库版本。默认模式为低延迟设备分段，桌面端使用 `--desktop` 保留较长的分句。两种模式共用中英文归一化、读音模型和词典。推理不依赖 Python 分词或发音库。

## 许可与商业合作

SurdAI 自有部分采用 [PolyForm Noncommercial License 1.0.0](LICENSE)，仅限非商业使用。[第三方材料和单独标注许可的文件](NOTICE.md)沿用各自的许可条款。

商业授权与合作请联系 [contact@surdai.com](mailto:contact@surdai.com)。
