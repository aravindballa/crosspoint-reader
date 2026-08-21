#!/usr/bin/env python3
"""Download Readwise Reader documents matching a tag as EPUBs.

Primary path is on-device: Settings → System → Readwise (API key + tag, then
Download). This host-side tool is an optional bulk alternative when you want to
copy files onto the SD card from a computer.

CrossPoint cannot render PDFs, and Readwise's Reader API returns articles as
HTML (not PDF). Both the firmware and this script wrap that HTML in a minimal
EPUB 3. Original EPUB uploads are streamed from Readwise's raw_source_url.
PDF, video, tweet, highlight, and note documents are skipped.

Settings (both required — the script exits without calling the API if either
is missing):

    cp scripts/readwise.settings.example.yaml scripts/readwise.settings.yaml
    # set readwise_api_key and readwise_tag
    python3 scripts/readwise_download.py

CLI flags override the settings file:

    python3 scripts/readwise_download.py --api-key TOKEN --tag my-tag --out ./readwise-epubs
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path
from typing import Any
from xml.sax.saxutils import escape

AUTH_URL = "https://readwise.io/api/v2/auth/"
LIST_URL = "https://readwise.io/api/v3/list/"
USER_AGENT = "CrossPoint-readwise-download"
DEFAULT_SETTINGS = Path(__file__).resolve().parent / "readwise.settings.yaml"
EXAMPLE_SETTINGS = Path(__file__).resolve().parent / "readwise.settings.example.yaml"
DEFAULT_OUTPUT = Path("./readwise-epubs")
SKIP_CATEGORIES = frozenset({"highlight", "note", "video", "tweet", "pdf"})
WRAP_CATEGORIES = frozenset({"article", "email", "rss", "epub"})
VOID_TAGS = frozenset(
    {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"}
)
BODY_RE = re.compile(r"<body[^>]*>(.*)</body>", re.DOTALL | re.IGNORECASE)
HEAD_RE = re.compile(r"<head[^>]*>.*?</head>", re.DOTALL | re.IGNORECASE)
HTML_TAG_RE = re.compile(r"</?html[^>]*>", re.IGNORECASE)
XML_DECL_RE = re.compile(r"<\?xml[^?]*\?>")
DOCTYPE_RE = re.compile(r"<!DOCTYPE[^>]*>", re.IGNORECASE)
SCRIPT_RE = re.compile(r"<script\b[^>]*>.*?</script>", re.DOTALL | re.IGNORECASE)
AMPERSAND_RE = re.compile(r"&(?![#a-zA-Z0-9]+;)")
VOID_TAG_RE = re.compile(r"<([a-zA-Z][a-zA-Z0-9]*)(\s[^>]*?)?\s*/?>")
FILENAME_RE = re.compile(r"[^A-Za-z0-9._-]+")

CHAPTER_CSS = """
body {
    font-family: Georgia, 'Times New Roman', serif;
    font-size: 1em;
    line-height: 1.5;
    margin: 1em 1.2em;
    color: #111;
}
h1 { font-size: 1.6em; margin: 0 0 0.4em; }
.byline { font-style: italic; color: #444; margin: 0 0 1.2em; }
img { max-width: 100%; height: auto; }
p { margin: 0.6em 0; }
blockquote { margin: 0.8em 1em; color: #333; }
"""


class ConfigError(Exception):
    """User-facing configuration problem; print and exit 1."""


def load_simple_yaml(path: Path) -> dict[str, str]:
    """Parse a flat `key: value` YAML file. Comments and quotes are allowed."""
    settings: dict[str, str] = {}
    for raw_line in path.read_text(encoding="utf-8").splitlines():
        line = raw_line.split("#", 1)[0].strip()
        if not line or ":" not in line:
            continue
        key, value = line.split(":", 1)
        settings[key.strip()] = value.strip().strip("'\"")
    return settings


def merge_settings(settings_path: Path | None, api_key: str, tag: str, output_dir: str) -> tuple[str, str, Path]:
    file_values: dict[str, str] = {}
    if settings_path is not None:
        if not settings_path.is_file():
            raise ConfigError(
                f"Settings file not found: {settings_path}\n"
                f"Copy {EXAMPLE_SETTINGS} to {DEFAULT_SETTINGS} and set "
                "readwise_api_key and readwise_tag."
            )
        file_values = load_simple_yaml(settings_path)

    merged_key = api_key or file_values.get("readwise_api_key", "")
    merged_tag = tag or file_values.get("readwise_tag", "")
    merged_out = output_dir or file_values.get("output_dir", "") or str(DEFAULT_OUTPUT)

    missing = []
    if not merged_key:
        missing.append("readwise_api_key")
    if not merged_tag:
        missing.append("readwise_tag")
    if missing:
        raise ConfigError(
            "API key and tag are both required. Missing: "
            + ", ".join(missing)
            + f".\nSet them in {settings_path or DEFAULT_SETTINGS} or pass --api-key and --tag."
        )
    return merged_key, merged_tag, Path(merged_out)


def mask_token(token: str) -> str:
    if len(token) <= 8:
        return "****"
    return f"{token[:2]}****{token[-4:]}"


def sanitize_filename(title: str, doc_id: str) -> str:
    slug = FILENAME_RE.sub("-", title).strip("-._")
    slug = slug[:80] or "untitled"
    safe_id = FILENAME_RE.sub("-", doc_id).strip("-") or "id"
    return f"{slug}-{safe_id}.epub"


def extract_body(html_content: str) -> str:
    if not html_content or not html_content.strip():
        return "<p></p>"
    text = html_content
    match = BODY_RE.search(text)
    if match:
        text = match.group(1)
    else:
        text = HEAD_RE.sub("", text)
        text = HTML_TAG_RE.sub("", text)
    text = XML_DECL_RE.sub("", text)
    text = DOCTYPE_RE.sub("", text)
    text = SCRIPT_RE.sub("", text)
    text = AMPERSAND_RE.sub("&amp;", text)
    text = _close_void_tags(text)
    text = text.strip()
    return text or "<p></p>"


def _close_void_tags(html: str) -> str:
    def replacer(match: re.Match[str]) -> str:
        raw = match.group(0)
        if raw.endswith("/>"):
            return raw
        tag = match.group(1).lower()
        if tag not in VOID_TAGS:
            return raw
        inner = raw[:-1].rstrip()
        return inner + " />"

    return VOID_TAG_RE.sub(replacer, html)


def write_article_epub(
    dest: Path,
    doc_id: str,
    title: str,
    author: str,
    language: str,
    html_content: str,
) -> None:
    """Write a one-chapter EPUB 3 from Reader html_content."""
    xml_title = escape(title or "Untitled")
    xml_author = escape(author or "Unknown")
    xml_lang = escape(language or "en")
    xml_id = escape(doc_id)
    body = extract_body(html_content)

    chapter = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        "<!DOCTYPE html>\n"
        '<html xmlns="http://www.w3.org/1999/xhtml" '
        f'xml:lang="{xml_lang}" lang="{xml_lang}">\n'
        f"<head><title>{xml_title}</title>\n"
        '<link rel="stylesheet" type="text/css" href="style.css"/>\n'
        "</head>\n<body>\n"
        f"<h1>{xml_title}</h1>\n"
        f'<p class="byline">{xml_author}</p>\n'
        f"{body}\n"
        "</body>\n</html>"
    )
    nav = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        "<!DOCTYPE html>\n"
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops">\n'
        f"<head><title>{xml_title}</title></head>\n"
        "<body>\n"
        '  <nav epub:type="toc">\n'
        "    <ol>\n"
        f'      <li><a href="chapter1.xhtml">{xml_title}</a></li>\n'
        "    </ol>\n"
        "  </nav>\n"
        "</body>\n</html>"
    )
    opf = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="uid">\n'
        '  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">\n'
        f'    <dc:identifier id="uid">readwise-{xml_id}</dc:identifier>\n'
        f"    <dc:title>{xml_title}</dc:title>\n"
        f"    <dc:creator>{xml_author}</dc:creator>\n"
        f"    <dc:language>{xml_lang}</dc:language>\n"
        "  </metadata>\n"
        "  <manifest>\n"
        '    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>\n'
        '    <item id="css" href="style.css" media-type="text/css"/>\n'
        '    <item id="chapter1" href="chapter1.xhtml" media-type="application/xhtml+xml"/>\n'
        "  </manifest>\n"
        "  <spine>\n"
        '    <itemref idref="chapter1"/>\n'
        "  </spine>\n"
        "</package>"
    )
    container = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">\n'
        "  <rootfiles>\n"
        '    <rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/>\n'
        "  </rootfiles>\n"
        "</container>"
    )

    dest.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(dest, "w", zipfile.ZIP_DEFLATED) as epub:
        epub.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        epub.writestr("META-INF/container.xml", container)
        epub.writestr("OEBPS/content.opf", opf)
        epub.writestr("OEBPS/nav.xhtml", nav)
        epub.writestr("OEBPS/style.css", CHAPTER_CSS.strip() + "\n")
        epub.writestr("OEBPS/chapter1.xhtml", chapter)


def _open(url: str, token: str | None = None, timeout: int = 60):
    headers = {"User-Agent": USER_AGENT}
    if token:
        headers["Authorization"] = f"Token {token}"
    request = urllib.request.Request(url, headers=headers)
    return urllib.request.urlopen(request, timeout=timeout)


def request_with_retry(url: str, token: str | None = None, retries: int = 5):
    last_error: Exception | None = None
    for _ in range(retries):
        try:
            return _open(url, token)
        except urllib.error.HTTPError as err:
            last_error = err
            if err.code == 429:
                wait = int(err.headers.get("Retry-After", "20") or "20")
                print(f"Rate limited; waiting {wait}s…")
                time.sleep(max(wait, 1))
                continue
            raise
        except urllib.error.URLError as err:
            last_error = err
            time.sleep(2)
    raise last_error or RuntimeError(f"request failed: {url}")


def check_auth(token: str) -> None:
    try:
        with request_with_retry(AUTH_URL, token) as response:
            if response.status != 204:
                raise ConfigError(f"Readwise auth returned HTTP {response.status}, expected 204.")
    except urllib.error.HTTPError as err:
        if err.code in (401, 403):
            raise ConfigError("Readwise API key was rejected. Check the token at https://readwise.io/access_token")
        raise ConfigError(f"Readwise auth failed: HTTP {err.code}")


def fetch_documents(token: str, tag: str) -> list[dict[str, Any]]:
    documents: list[dict[str, Any]] = []
    cursor: str | None = None
    while True:
        params = {
            "tag": tag,
            "withHtmlContent": "true",
            "withRawSourceUrl": "true",
            "limit": "100",
        }
        if cursor:
            params["pageCursor"] = cursor
        url = LIST_URL + "?" + urllib.parse.urlencode(params)
        with request_with_retry(url, token) as response:
            payload = json.loads(response.read().decode("utf-8"))
        documents.extend(payload.get("results") or [])
        cursor = payload.get("nextPageCursor") or None
        if not cursor:
            break
    return documents


def download_url_to_file(url: str, dest: Path) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    try:
        with request_with_retry(url) as response, tmp.open("wb") as out:
            while True:
                chunk = response.read(8192)
                if not chunk:
                    break
                out.write(chunk)
        tmp.replace(dest)
    except Exception:
        if tmp.exists():
            tmp.unlink()
        raise


def document_title(doc: dict[str, Any]) -> str:
    return (doc.get("title") or "").strip() or "Untitled"


def should_skip(doc: dict[str, Any]) -> str | None:
    if doc.get("parent_id"):
        return "highlight/note child"
    category = (doc.get("category") or "").lower()
    if category in SKIP_CATEGORIES:
        return category or "unsupported category"
    if category and category not in WRAP_CATEGORIES:
        return category
    return None


def export_document(doc: dict[str, Any], output_dir: Path) -> str:
    """Export one document. Returns 'wrote', 'skipped', or 'exists'."""
    doc_id = str(doc.get("id") or "")
    if not doc_id:
        return "skipped"
    reason = should_skip(doc)
    if reason:
        print(f"  skip {doc_id}: {reason}")
        return "skipped"

    title = document_title(doc)
    dest = output_dir / sanitize_filename(title, doc_id)
    if dest.exists():
        print(f"  exists {dest.name}")
        return "exists"

    category = (doc.get("category") or "").lower()
    raw_url = (doc.get("raw_source_url") or "").strip()
    if category == "epub" and raw_url:
        print(f"  download {dest.name}")
        download_url_to_file(raw_url, dest)
        return "wrote"

    html_content = doc.get("html_content") or ""
    if not html_content.strip():
        print(f"  skip {doc_id}: no html_content")
        return "skipped"

    print(f"  wrap {dest.name}")
    write_article_epub(
        dest,
        doc_id=doc_id,
        title=title,
        author=(doc.get("author") or "").strip() or "Unknown",
        language=(doc.get("language") or "en").strip() or "en",
        html_content=html_content,
    )
    return "wrote"


def run_self_test() -> int:
    failures = 0

    def check(cond: bool, message: str) -> None:
        nonlocal failures
        if cond:
            print(f"  ok  {message}")
        else:
            failures += 1
            print(f"  FAIL {message}")

    try:
        merge_settings(None, "", "tag", "")
        check(False, "empty key is rejected")
    except ConfigError as err:
        check("readwise_api_key" in str(err), "empty key is rejected")

    try:
        merge_settings(None, "token", "", "")
        check(False, "empty tag is rejected")
    except ConfigError as err:
        check("readwise_tag" in str(err), "empty tag is rejected")

    try:
        merge_settings(None, "", "", "")
        check(False, "both missing is rejected")
    except ConfigError as err:
        check("readwise_api_key" in str(err) and "readwise_tag" in str(err), "both missing is rejected")

    key, tag, out = merge_settings(None, "token-value", "later", "/tmp/out")
    check(key == "token-value" and tag == "later" and out == Path("/tmp/out"), "CLI key and tag merge")

    yaml_path = Path("/tmp/readwise-download-self-test.yaml")
    yaml_path.write_text(
        "readwise_api_key: file-token\nreadwise_tag: file-tag\noutput_dir: /tmp/from-file\n", encoding="utf-8"
    )
    key, tag, out = merge_settings(yaml_path, "", "", "")
    check(key == "file-token" and tag == "file-tag" and out == Path("/tmp/from-file"), "settings file merge")
    key, tag, out = merge_settings(yaml_path, "cli-token", "cli-tag", "")
    check(key == "cli-token" and tag == "cli-tag", "CLI overrides settings file")
    yaml_path.unlink(missing_ok=True)

    check(sanitize_filename("Hello, World!", "01abc") == "Hello-World-01abc.epub", "filename sanitize")
    check(sanitize_filename("", "01abc") == "untitled-01abc.epub", "empty title filename")

    skip_child = should_skip({"id": "1", "parent_id": "2", "category": "highlight"})
    check(skip_child is not None, "skip highlight children")
    check(should_skip({"id": "1", "category": "pdf"}) == "pdf", "skip pdf")
    check(should_skip({"id": "1", "category": "article"}) is None, "keep article")

    tmp = Path("/tmp/readwise-download-self-test.epub")
    if tmp.exists():
        tmp.unlink()
    write_article_epub(
        tmp,
        doc_id="testdoc",
        title="Test Article",
        author="Ada",
        language="en",
        html_content="<p>Hello & goodbye</p><br><img src='x.png'>",
    )
    with zipfile.ZipFile(tmp) as zf:
        names = set(zf.namelist())
        check(zf.namelist()[0] == "mimetype", "mimetype is first")
        check(zf.getinfo("mimetype").compress_type == zipfile.ZIP_STORED, "mimetype uncompressed")
        check(
            names >= {"mimetype", "META-INF/container.xml", "OEBPS/content.opf", "OEBPS/chapter1.xhtml", "OEBPS/nav.xhtml"},
            "epub members present",
        )
        chapter = zf.read("OEBPS/chapter1.xhtml").decode("utf-8")
        check("Hello &amp; goodbye" in chapter, "ampersand escaped in body")
        check("<br />" in chapter and "<img " in chapter and "/>" in chapter, "void tags closed")
        opf = zf.read("OEBPS/content.opf").decode("utf-8")
        check("readwise-testdoc" in opf and "Test Article" in opf, "opf metadata")
    tmp.unlink(missing_ok=True)

    if failures:
        print(f"self-test: {failures} failure(s)")
        return 1
    print("self-test: all passed")
    return 0


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument(
        "--settings",
        type=Path,
        default=DEFAULT_SETTINGS,
        help=f"YAML settings file (default: {DEFAULT_SETTINGS})",
    )
    parser.add_argument("--api-key", default="", help="Readwise access token (overrides settings file)")
    parser.add_argument("--tag", default="", help="Reader tag to export (overrides settings file)")
    parser.add_argument("--out", default="", help="Output directory for EPUBs")
    parser.add_argument("--self-test", action="store_true", help="Run offline checks and exit")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv if argv is not None else sys.argv[1:])
    if args.self_test:
        return run_self_test()

    settings_path: Path | None = args.settings
    if settings_path is not None and not settings_path.is_file():
        if settings_path == DEFAULT_SETTINGS:
            # Default path is optional when --api-key and --tag are given.
            settings_path = None
        else:
            print(
                f"Settings file not found: {args.settings}\n"
                f"Copy {EXAMPLE_SETTINGS} to {DEFAULT_SETTINGS} and set "
                "readwise_api_key and readwise_tag.",
                file=sys.stderr,
            )
            return 1
    try:
        token, tag, output_dir = merge_settings(settings_path, args.api_key, args.tag, args.out)
    except ConfigError as err:
        print(err, file=sys.stderr)
        return 1

    try:
        check_auth(token)
    except ConfigError as err:
        print(err, file=sys.stderr)
        return 1
    except urllib.error.URLError as err:
        print(f"Network error talking to Readwise: {err}", file=sys.stderr)
        return 1

    print(f"Auth ok (token {mask_token(token)}); tag {tag!r}; out {output_dir}")
    print("Listing documents…")
    try:
        documents = fetch_documents(token, tag)
    except urllib.error.HTTPError as err:
        print(f"List request failed: HTTP {err.code}", file=sys.stderr)
        return 1
    except urllib.error.URLError as err:
        print(f"Network error talking to Readwise: {err}", file=sys.stderr)
        return 1

    print(f"Found {len(documents)} document(s) for tag {tag!r}")
    wrote = skipped = exists = 0
    output_dir.mkdir(parents=True, exist_ok=True)
    for doc in documents:
        result = export_document(doc, output_dir)
        if result == "wrote":
            wrote += 1
        elif result == "exists":
            exists += 1
        else:
            skipped += 1
    print(f"Done. wrote={wrote} exists={exists} skipped={skipped}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
