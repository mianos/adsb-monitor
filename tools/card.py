#!/usr/bin/env python3
"""Render docs/quickstart.md as the printable card (docs/quickstart.html).

The markdown is the source of truth; this is the one page that has to look right on
paper, so it carries its own small converter rather than a dependency. It handles the
subset the card uses: headings, paragraphs, lists, tables, rules, bold, italic,
inline code and links.
"""
import html
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "docs" / "quickstart.md"
OUT = ROOT / "docs" / "quickstart.html"

CSS = """
@page { size: A4; margin: 14mm 16mm 12mm; }
body { font: 10.5pt/1.38 -apple-system, "Helvetica Neue", Arial, sans-serif; color: #16181c; margin: 0; }
h1 { font-size: 19pt; line-height: 1.15; margin: 0 0 6pt; letter-spacing: -.01em; }
h2 { font-size: 12.5pt; margin: 12pt 0 4pt; page-break-after: avoid; }
p { margin: 0 0 6pt; }
p.lead { color: #555; font-size: 9.5pt; font-style: italic; }
ul, ol { margin: 0 0 6pt 16pt; padding: 0; }
li { margin-bottom: 2pt; }
table { width: 100%; border-collapse: collapse; font-size: 9pt; margin: 2pt 0 7pt; }
th { text-align: left; font-size: 8.5pt; text-transform: uppercase; letter-spacing: .04em; color: #666;
     border-bottom: 1pt solid #999; padding: 3pt 6pt 3pt 0; }
td { vertical-align: top; padding: 3pt 6pt 3pt 0; border-bottom: .5pt solid #d6d6d6; }
td:first-child { width: 38%; font-weight: 600; }
em { color: #3a3d44; }
code { font-family: Menlo, "SF Mono", monospace; font-size: 9.5pt; background: #f1f2f4; padding: 0 2pt; border-radius: 2pt; }
hr { border: 0; border-top: .5pt solid #c9c9c9; margin: 11pt 0 7pt; }
a { color: #1d4ed8; text-decoration: none; }
.foot { font-size: 8.5pt; color: #666; }
"""


def inline(text: str) -> str:
    text = html.escape(text, quote=False)
    text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r'<a href="\2">\1</a>', text)
    text = re.sub(r"\*\*([^*]+)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"(?<!\*)\*([^*]+)\*(?!\*)", r"<em>\1</em>", text)
    text = re.sub(r"`([^`]+)`", r"<code>\1</code>", text)
    return text


def cells(line: str) -> list[str]:
    return [c.strip() for c in line.strip().strip("|").split("|")]


def convert(md: str) -> str:
    lines = md.splitlines()
    out: list[str] = []
    i = 0
    in_list: str | None = None
    while i < len(lines):
        line = lines[i]
        if not line.strip():
            if in_list:
                out.append(f"</{in_list}>")
                in_list = None
            i += 1
            continue
        if line.startswith("## "):
            if in_list:
                out.append(f"</{in_list}>")
                in_list = None
            out.append(f"<h2>{inline(line[3:])}</h2>")
            i += 1
            continue
        if line.startswith("# "):
            out.append(f"<h1>{inline(line[2:])}</h1>")
            i += 1
            continue
        if line.strip() == "---":
            if in_list:
                out.append(f"</{in_list}>")
                in_list = None
            out.append("<hr>")
            i += 1
            continue
        if line.startswith("|"):
            if in_list:
                out.append(f"</{in_list}>")
                in_list = None
            header = cells(line)
            body = []
            i += 2  # skip the |---| separator
            while i < len(lines) and lines[i].startswith("|"):
                body.append(cells(lines[i]))
                i += 1
            out.append("<table><thead><tr>" + "".join(f"<th>{inline(c)}</th>" for c in header) + "</tr></thead><tbody>")
            for row in body:
                out.append("<tr>" + "".join(f"<td>{inline(c)}</td>" for c in row) + "</tr>")
            out.append("</tbody></table>")
            continue
        m = re.match(r"^(\d+)\.\s+(.*)$", line)
        if m:
            if in_list != "ol":
                if in_list:
                    out.append(f"</{in_list}>")
                out.append("<ol>")
                in_list = "ol"
            text = m.group(2)
            i += 1
            # A wrapped item continues on an indented line; joining it keeps the
            # numbering one list instead of restarting it at 1.
            while i < len(lines) and lines[i].startswith((" ", "\t")) and lines[i].strip():
                text += " " + lines[i].strip()
                i += 1
            out.append(f"<li>{inline(text)}</li>")
            continue
        if line.startswith("- "):
            if in_list != "ul":
                if in_list:
                    out.append(f"</{in_list}>")
                out.append("<ul>")
                in_list = "ul"
            text = line[2:]
            i += 1
            while i < len(lines) and lines[i].startswith((" ", "\t")) and lines[i].strip():
                text += " " + lines[i].strip()
                i += 1
            out.append(f"<li>{inline(text)}</li>")
            continue
        if in_list:
            out.append(f"</{in_list}>")
            in_list = None
        para = [line.strip()]
        i += 1
        while i < len(lines) and lines[i].strip() and not re.match(r"^(#|\||- |\d+\.|---)", lines[i]):
            para.append(lines[i].strip())
            i += 1
        text = " ".join(para)
        klass = ' class="lead"' if text.startswith("*The card") else ""
        out.append(f"<p{klass}>{inline(text)}</p>")
    if in_list:
        out.append(f"</{in_list}>")
    return "\n".join(out)


def main() -> int:
    md = SRC.read_text()
    body = convert(md)
    page = f"""<!doctype html>
<html><head><meta charset="utf-8"><title>Setting up your aircraft monitor</title>
<style>{CSS}</style></head><body>
{body}
</body></html>
"""
    OUT.write_text(page)
    print(f"{OUT} ({len(page)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
