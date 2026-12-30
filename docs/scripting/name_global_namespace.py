"""Completes what docfx writes for the types without a namespace.

docfx puts them under the globalNamespaceId of docfx.json, but leaves that namespace without a name, so the
sidebar does not list it, and writes some links to its types without the id ("Vector3.html" for
"Global.Vector3.html"). Run between `docfx metadata` and `docfx build`:

    python name_global_namespace.py <folder of the API .yml files> <globalNamespaceId>
"""

import re
import sys
from pathlib import Path


def fix_links(text: str, namespace: str, pages: set) -> str:
    """Adds the namespace to the page names and the anchors of links that lack it."""

    def add_namespace(match: re.Match) -> str:
        page = "%s.%s" % (namespace, match.group(2))
        return match.group(1) + page if page in pages else match.group(0)

    text = re.sub(r"(\bhref: )([\w-]+)(?=\.html)", add_namespace, text)
    return re.sub(r"(\bhref: %s\.(\w+)(?:-\d+)?\.html#)(?=\2_)" % re.escape(namespace), r"\g<1>%s_" % namespace, text)


def fix_name(text: str, namespace: str) -> str:
    """Names the namespace where docfx left its name empty."""
    return re.sub(r"^(\s*(?:name|nameWithType|fullName): )''$", r"\g<1>%s" % namespace, text, flags=re.MULTILINE)


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    folder = Path(sys.argv[1])
    namespace = sys.argv[2]
    files = sorted(folder.glob("*.yml"))
    pages = {file.stem for file in files}
    if namespace not in pages:
        print("No %s.yml in %s: is globalNamespaceId set in docfx.json?" % (namespace, folder), file=sys.stderr)
        return 1
    for file in files:
        old_text = file.read_text(encoding="utf-8")
        text = fix_links(old_text, namespace, pages)
        if file.stem in (namespace, "toc"):
            text = fix_name(text, namespace)
        if text != old_text:
            file.write_text(text, encoding="utf-8", newline="\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
