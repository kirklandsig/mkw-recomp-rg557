"""android/scripts/embed.py OUT_DIR: the files the runtime takes in with #embed (fonts, the changelog) as lists of bytes, for the
NDK's clang 19.0.1, which does not know #embed. Each source names both: #include <embed/NAME.inc> for Android, then its #embed."""
import re
import sys
from pathlib import Path

RUNTIME = Path(__file__).resolve().parents[2] / 'runtime'
PAIR = re.compile(r'#include <embed/([\w.-]+)>\s*#else\s*#embed "([^"]+)"')


def main() -> None:
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    found: dict[str, Path] = {}
    for src in sorted(RUNTIME.rglob('*.cpp')):
        text = src.read_text(encoding='utf-8')
        pairs = PAIR.findall(text)
        if len(pairs) != text.count('#include <embed/'):
            sys.exit(f'{src}: an <embed/...> without its #embed')
        for name, path in pairs:
            found[name] = (src.parent / path).resolve()
    for name, path in found.items():
        text = ','.join(map(str, path.read_bytes())) + '\n'
        inc = out / name
        if not inc.is_file() or inc.read_text() != text:   # an unchanged one keeps its time: nothing is compiled again
            inc.write_text(text)
    print(f'{len(found)} embedded files')


main()
