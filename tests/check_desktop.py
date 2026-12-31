"""Desktop mode preserves long clauses without changing device chunking."""

from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]


def clauses(text, *args):
    return subprocess.check_output(
        [root / "build/src/g2p-frontend", root / "assets", "--literal", *args],
        input=text + "\n", encoding="utf-8",
    ).splitlines()


short = "Hello，明天见。"
assert clauses(short) == clauses(short, "--desktop")
long = "This is a test of speech synthesis with a long sentence " * 4 + "today."
assert len(clauses(long)) > 1
assert len(clauses(long, "--desktop")) == 1


# Exercise the public Mandarin CLI with the same dictionary as synthesis.
examples = {
    "他和她的瑜伽课": "ta1 he2 ta1 de5 yu2 jia1 ke4",
    "暖和": "nuan3 huo5",
    "和面": "huo2 mian4",
    "随声附和": "sui2 sheng1 fu4 he4",
    "目的地": "mu4 di4 di4",
    "强行通过": "qiang2 xing2 tong1 guo4",
    "门锁长了一层锈": "men2 suo3 zhang3 le5 yi1 ceng2 xiu4",
    "树枝长出了新芽": "shu4 zhi1 zhang3 chu1 le5 xin1 ya2",
    "电缆太长了": "dian4 lan3 tai4 chang2 le5",
    "长了两米": "chang2 le5 liang3 mi3",
    "找得到": "zhao3 de5 dao4",
}
actual = subprocess.check_output(
    [root / "build/src/g2p", root / "assets/model.bin", "--dict", root / "assets/lexicon.bin"],
    input="\n".join(examples) + "\n", encoding="utf-8",
)
assert actual.splitlines() == list(examples.values())


# Test the complete English path, including pronunciation and word boundaries.
assert clauses("We live near St. Louis.") == clauses("We live near Saint Louis.")
assert clauses("Turn on Elm St. today.") == clauses("Turn on Elm Street today.")
assert clauses("Please re-sign.") != clauses("Please resign.")
assert clauses("OpenStreetMap") == clauses("Open Street Map")
assert clauses("MacArthur") != clauses("Mac Arthur")
assert clauses("Children under 12 may enter.") == clauses("Children under twelve may enter.")
assert clauses("The first 8 march together.") == clauses("The first eight march together.")

# Erhua uses a neutral vowel. A full 儿 retains its lexical tone.
for phrase in ("等会儿", "一会儿", "这会儿"):
    assert clauses(phrase, "--desktop")[0].endswith(" 270:7 2:0")
assert " 270:4 " in clauses("女儿", "--desktop")[0]
assert " 270:4 " in clauses("儿童", "--desktop")[0]
