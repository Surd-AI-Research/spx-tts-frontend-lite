"""Score Mandarin target characters using the local C++ CLI."""
import argparse
import subprocess
from pathlib import Path

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--build', type=Path, default=Path('build'))
parser.add_argument('--cpp-dir', type=Path, help='directory containing test.sent and test.lb')
args = parser.parse_args()


def score(name, rows):
    request = ''.join(f'{i}\t{s}\n' for i, s, _ in rows)
    result = subprocess.run([args.build / 'src/g2p', root / 'assets/model.bin',
                             '--target', '--dict', root / 'assets/lexicon.bin'],
                            input=request, encoding='utf8', capture_output=True, check=True)
    predictions = result.stdout.splitlines()
    if not rows or len(rows) != len(predictions):
        raise ValueError(f'{name}: {len(rows)} targets, {len(predictions)} predictions')
    correct = sum(p.replace('u:', 'v') == label.replace('u:', 'v')
                  for p, (_, _, label) in zip(predictions, rows))
    print(f'{name}: {correct}/{len(rows)} ({100 * correct / len(rows):.2f}%)')


for fixture in ['readings', 'fallback_readings']:
    lines = (root / f'fixtures/{fixture}.tsv').read_text('utf8').splitlines()
    score(fixture, [line.split('\t') for line in lines if line and not line.startswith('#')])

if args.cpp_dir:
    sentences, labels = [(args.cpp_dir / f'test.{ext}').read_text('utf8').splitlines()
                         for ext in ('sent', 'lb')]
    if len(sentences) != len(labels):
        raise ValueError('CPP sentence and label counts differ')
    rows = []
    for line, label in zip(sentences, labels):
        left, target, right = line.split('▁')
        rows.append((len(left), left + target + right, label.strip()))
    score('CPP', rows)
