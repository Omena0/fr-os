#!/usr/bin/env python3
"""Check that the sidebars in docs/config.json and the pages in docs/src/ fit together."""
import json
import os
import re
import sys

DOCS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "docs")
LINK = re.compile(r"\]\(([^)#\s]+\.md)(?:#[^)]*)?\)")


def main():
    with open(os.path.join(DOCS, "config.json"), encoding="utf-8") as f:
        config = json.load(f)
    source = os.path.join(DOCS, config["src_dir"])
    pages = {os.path.relpath(os.path.join(folder, name), source)[:-3]
             for folder, _, names in os.walk(source) for name in names if name.endswith(".md")}
    listed = [slug for group in config["sidebar"].values() for section in group.values()
              for slug in section]
    prefix = config["site_path_prefix"].rstrip("/") + "/"
    linked = {href.removeprefix(prefix).removesuffix(".html")
              for href in config["header_links"].values()}

    problems = [f"{page}.md is not in a sidebar" for page in sorted(pages - set(listed))]
    problems += [f"the sidebar has {page}, which does not exist"
                 for page in sorted((set(listed) | linked) - pages)]
    problems += [f"{page} is in the sidebars twice" for page in sorted(set(listed))
                 if listed.count(page) > 1]
    for page in sorted(pages):
        path = os.path.join(source, page + ".md")
        with open(path, encoding="utf-8") as f:
            for link in LINK.findall(f.read()):
                if "://" not in link and \
                        not os.path.exists(os.path.join(os.path.dirname(path), link)):
                    problems.append(f"{page}.md links to {link}, which does not exist")
    for problem in problems:
        print(f"docs: {problem}")
    print(f"docs: {len(pages)} pages, {len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
