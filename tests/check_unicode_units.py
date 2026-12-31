"""Replay every Unicode unit mapping with the same value in both languages."""
import argparse
from pathlib import Path
import re
from subprocess import check_output


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('frontend', type=Path)
    args = cli.parse_args()
    root = Path(__file__).resolve().parents[1]
    table = (root / 'src/normalization/unicode_units.inc').read_text()
    pairs = [(chr(int(cp, 16)), ascii_unit) for cp, ascii_unit in re.findall(r'\{0x([\da-f]+), U"([^"]+)"\}', table)]
    rows = []
    for glyph, name in pairs:
        for template in ('温度读数是5{}。', 'The temperature reading is 12{}.'):
            rows.extend((template.format(glyph), template.format(name)))
    values = check_output([args.frontend.resolve(), '--normalize'], text=True, input='\n'.join(rows) + '\n').splitlines()
    assert len(values) == len(rows)
    for index in range(0, len(values), 2):
        if values[index] != values[index + 1]:
            raise SystemExit(f'{rows[index]} -> {values[index]} differs from {values[index + 1]}')
    print(f'{len(pairs)} Unicode unit glyphs match their canonical readings in both languages')
    mixed = [line.split('\t', 1) for line in (root / 'fixtures/mixed_units.tsv').read_text().splitlines()]
    spoken = check_output([args.frontend.resolve(), '--normalize'], text=True,
                          input='\n'.join(raw for raw, _ in mixed) + '\n').splitlines()
    for (raw, expected), actual in zip(mixed, spoken, strict=True):
        if expected != actual:
            raise SystemExit(f'{raw} -> {actual}, expected {expected}')
    print(f'{len(mixed)} mixed-script unit readings passed')

    network = {
        '该电脑支持 802.11ax 网络。': '该电脑支持八零二点一一 A X 网络 .',
        '以太网标准 802.3ab。': '以太网标准八零二点三 A B .',
        '频率为 802.11GHz。': '频率为八百零二点一一吉赫兹 .',
        '网络速度快，样品重 802.11g。': '网络速度快 , 样品重八百零二点一一克 .',
        '带宽为 5 Gbit/s。': '带宽为五吉比特每秒 .',
        '带宽为 20MBps。': '带宽为二十兆字节每秒 .',
        'It was 1 Gbit/s.': 'It was one gigabit per second .',
        'It transfers 20 MB/s.': 'It transfers twenty megabytes per second .',
        'It transfers 20 Mbit/s.': 'It transfers twenty megabits per second .',
    }
    spoken = check_output([args.frontend.resolve(), '--normalize'], text=True,
                          input='\n'.join(network) + '\n').splitlines()
    for (raw, expected), actual in zip(network.items(), spoken, strict=True):
        if expected != actual:
            raise SystemExit(f'{raw} -> {actual}, expected {expected}')
    print(f'{len(network)} networking and measurement readings passed')


if __name__ == '__main__':
    main()
