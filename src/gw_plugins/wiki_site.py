"""Turns a page made by the doc generators of this folder into a page of the mod site.

The wiki lives in the site repo: <GW>/gw-site/src/content/docs/wiki/ (Astro + Starlight). The generators
(gen_plugin_api_index.py, gen_events_list.py) still render the old GitLab markdown - an H1 "Раздел "..."", a {{TOC}}
marker, a hand-made "Содержание" list and absolute GitLab links (also inside events_meta.json). to_site() converts that:

- the H1 is dropped (Starlight shows the frontmatter title); the frontmatter of the page on disk is kept as it is
  (title, description, sidebar label and order), a new page gets a frontmatter with the title of the H1;
- {{TOC}} and the "Содержание" / "Оглавление" block are dropped (the site builds the menu and "On this page");
- links https://gitlab.com/great-war/wiki/-/tree/master/doc/<path>[#anchor] and wiki:<path>[#anchor] become relative
  site links ("../events/#anchor"); GitLab heading ids are mapped to the ids the site makes (github-slugger), read from
  the headings of the target page on disk;
- raw <tags> that are not HTML (e.g. <id> in a table cell) are escaped outside code, so the page renders them.

Used by: gen_plugin_api_index.py, gen_events_list.py.
"""

import json
import os
import posixpath
import re
import unicodedata

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))  # xray-16/src/gw_plugins
ROOT = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "..", ".."))  # GW: xray-16, gw-site, GlobalWar side by side
SITE_WIKI = os.path.join(ROOT, "gw-site", "src", "content", "docs", "wiki")

# Prefix of links the generators write: "wiki:" + path inside the wiki ("plugins/api/events.md#anchor").
LINK = "wiki:"

_GITLAB = re.compile(r"https?://gitlab\.com/great-war/wiki/-/(?:tree|blob)/master/doc/([^)\s\"'#]*)(#[^)\s\"']*)?")
_WIKI = re.compile(r"wiki:([^)\s\"'#]*)(#[^)\s\"']*)?")
_HTML_TAGS = set(
    "a abbr b blockquote br code dd del details div dl dt em h1 h2 h3 h4 h5 h6 hr i img ins kbd li mark ol p pre q s "
    "samp small span strong sub summary sup table tbody td tfoot th thead tr u ul var video source picture figure "
    "figcaption iframe center font".split())


def site_path(page):
    """File of a wiki page: "plugins/api/all.md" -> <GW>/gw-site/src/content/docs/wiki/plugins/api/all.md."""
    return os.path.join(SITE_WIKI, *page.split("/"))


# ---------------------------------------------------------------------------------------------
# Heading ids
# ---------------------------------------------------------------------------------------------

def _gh_slug(text, seen):
    """github-slugger: the ids the site gives to headings."""
    s = "".join(ch for ch in text.strip().lower() if ch in " -_" or unicodedata.category(ch)[0] in "LNM")
    s = s.replace(" ", "-")
    base, n = s, seen.get(s, 0)
    if n:
        while "%s-%d" % (base, n) in seen:
            n += 1
        s = "%s-%d" % (base, n)
    seen[base] = n + 1
    seen.setdefault(s, 1)
    return s


def _gitlab_slug(text, seen):
    """GitLab heading ids: punctuation removed, spaces -> '-', runs of '-' collapsed, -1/-2 for repeats."""
    s = "".join(ch for ch in text.strip().lower() if ch in " -_" or unicodedata.category(ch)[0] in "LNM")
    s = re.sub(r"-{2,}", "-", re.sub(r"\s", "-", s))
    base = s
    if base in seen:
        seen[base] += 1
        s = "%s-%d" % (base, seen[base])
    else:
        seen[base] = 0
    return s


def _heading_text(md):
    t = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", md)
    t = re.sub(r"</?([A-Za-z][\w-]*)[^<>]*>", lambda m: "" if m.group(1).lower() in _HTML_TAGS else m.group(0), t)
    t = t.replace("`", "").replace("**", "").replace("__", "")
    return re.sub(r"(?<!\w)[*_](.+?)[*_](?!\w)", r"\1", t).strip()


def _outside_code(text):
    """Lines of the text outside fenced code blocks."""
    fence = None
    for line in text.split("\n"):
        m = re.match(r"^\s*(```+|~~~+)", line)
        if m and (fence is None or (m.group(1)[0] == fence[0] and len(m.group(1)) >= len(fence))):
            fence = m.group(1) if fence is None else None
            continue
        if fence is None:
            yield line


_anchor_cache = {}


def _anchors(page, text=None):
    """{GitLab id or site id: site id} of the headings of a wiki page (h2 and below; h1 is the title)."""
    if text is None and page in _anchor_cache:
        return _anchor_cache[page]
    if text is None:
        path = site_path(page)
        text = open(path, encoding="utf-8").read() if os.path.isfile(path) else ""
    result, seen_gl, seen_gh = {}, {}, {}
    for line in _outside_code(text):
        m = re.match(r"^(#{1,6})\s+(.*?)\s*#*\s*$", line)
        if not m or len(m.group(1)) == 1:
            continue
        title = _heading_text(m.group(2))
        site_id = _gh_slug(title, seen_gh)
        result.setdefault(_gitlab_slug(title, seen_gl), site_id)
        result.setdefault(site_id, site_id)
    _anchor_cache[page] = result
    return result


# ---------------------------------------------------------------------------------------------
# Page
# ---------------------------------------------------------------------------------------------

def _page_url(doc_path):
    """"plugins/api/events.md" -> "plugins/api/events"; a README.md / index.md is its folder."""
    p = doc_path.strip("/")
    if p.startswith("doc/"):
        p = p[4:]
    name = posixpath.basename(p)
    if name in ("README.md", "index.md"):
        return posixpath.dirname(p)
    return p[:-3] if p.endswith(".md") else p


def _md_name(url):
    """Site url of a page -> its file inside the wiki ("plugins/api" -> "plugins/api/index.md")."""
    path = site_path(url + ".md")
    return url + ".md" if os.path.isfile(path) else url + "/index.md"


def _escape_tags(text):
    def repl(m):
        return m.group(0) if m.group(2).lower() in _HTML_TAGS else m.group(0).replace("<", "&lt;").replace(">", "&gt;")
    return re.sub(r"<(/?)([A-Za-z][\w:.-]*)([^<>]*)>", repl, text)


def _outside_inline_code(text, fn):
    parts = re.split(r"(`+[^`\n]*?`+)", text)
    return "".join(p if i % 2 else fn(p) for i, p in enumerate(parts))


def _frontmatter(text):
    m = re.match(r"^---\n.*?\n---\n", text or "", re.S)
    return m.group(0) if m else None


def to_site(rendered, page, old_text=None):
    """The generated markdown `rendered` as the site page `page` ("plugins/api/all.md"). `old_text` is the page on
    disk (its frontmatter is kept), None for a new page."""
    title, out, skip = None, [], False
    for line in rendered.split("\n"):
        s = line.strip()
        if title is None and re.match(r"^#\s+", s):
            title = re.sub(r'^Раздел\s+["«](.*)["»]$', r"\1", s[1:].strip())
            continue
        if s == "{{TOC}}":
            continue
        if re.match(r"^#{1,6}\s*(Оглавление|Содержание)\s*:?\s*$", s):
            skip = True
            continue
        if skip:
            if s == "" or re.match(r"^\s*([-*+]|\d+\.)\s", line):
                continue
            skip = False
        out.append(line)
    body = "\n".join(out)

    here = _page_url(page)
    own = _anchors(page, body)

    def link(m):
        target = _page_url(m.group(1) or "")
        anchor = (m.group(2) or "")[1:]
        if anchor:
            ids = own if target == here else _anchors(_md_name(target))
            anchor = "#" + ids.get(anchor, ids.get(anchor.lower(), anchor))
        rel = posixpath.relpath(target, here) if target != here else "."
        return (rel if rel != "." else ".") + "/" + anchor

    # links and tags are rewritten outside fenced code only
    chunks, fence, buf = [], None, []
    for line in body.split("\n"):
        m = re.match(r"^\s*(```+|~~~+)", line)
        if m and (fence is None or (m.group(1)[0] == fence[0] and len(m.group(1)) >= len(fence))):
            if fence is None:
                chunks.append((False, "\n".join(buf)))
                buf, fence = [line], m.group(1)
            else:
                buf.append(line)
                chunks.append((True, "\n".join(buf)))
                buf, fence = [], None
            continue
        buf.append(line)
    chunks.append((fence is not None, "\n".join(buf)))
    res = []
    for is_code, chunk in chunks:
        if not is_code:
            chunk = _WIKI.sub(link, _GITLAB.sub(link, chunk))
            chunk = _outside_inline_code(chunk, _escape_tags)
        res.append(chunk)
    body = re.sub(r"\n{3,}", "\n\n", "\n".join(res)).strip() + "\n"

    fm = _frontmatter(old_text)
    if fm is None:
        fm = "---\ntitle: %s\n---\n" % json.dumps(title or here, ensure_ascii=False)
    return fm + "\n" + body
