"""stock: polite Wikimedia Commons / direct-URL fetch with licence and credits bookkeeping.

Actions (the first positional argument):
  search QUERY            list candidates with licence, size and duration (one request)
  get KEY "File:T.ext"    download a Commons file (images as a 1920 px thumbnail) and record its credits
  getdirect KEY URL       download any http(s) URL (needs --page, --licence, --artist, --title)
  set KEY FIELD=VALUE...  edit fields of a credits entry (values are JSON when they parse)
  wikigrep PAGE REGEX     print regex matches from a Wikipedia article's plain text (one request)

Downloads go to --dir; credits.json sits next to them. The client is deliberately slow: one request
at a time, a delay before every request, a back-off on HTTP 429, and a generic User-Agent.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from collections.abc import Callable, Sequence
from typing import Any

from _common import (
    Output,
    WorkerError,
    finish,
    make_parser,
    parse_args,
    run_worker,
    say,
    warn,
)

USER_AGENT = "cutroom-stock/1.0 (open-source video toolbox; polite single-request client)"
COMMONS_API = "https://commons.wikimedia.org/w/api.php"
WIKIPEDIA_API = "https://en.wikipedia.org/w/api.php"
IMAGEINFO = "url|size|extmetadata|mime"
FREE_LICENCES = ("public domain", "cc0", "pd")
ACTIONS = ["search", "get", "getdirect", "set", "wikigrep"]
KINDS = ["bitmap", "video", "drawing", "any"]
MAX_ATTEMPTS = 8
BACKOFF_SECONDS = 60.0
BINARY_DELAY_FACTOR = 3.0
EXTENSIONS = {
    "image/jpeg": "jpg",
    "image/png": "png",
    "image/gif": "gif",
    "image/svg+xml": "svg",
    "image/tiff": "jpg",
    "video/webm": "webm",
    "video/ogg": "ogv",
    "application/ogg": "ogv",
    "video/mp4": "mp4",
    "video/mpeg": "mpg",
}
KEY_RE = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,100}")

Fetch = Callable[[str, bool], Any]  # (url, binary) -> parsed JSON, or bytes when binary


class Fetcher:
    """One request at a time, with a delay before each and a back-off on HTTP 429."""

    def __init__(
        self,
        delay: float = 4.0,
        sleep: Callable[[float], None] = time.sleep,
        opener: Callable[..., Any] = urllib.request.urlopen,
    ) -> None:
        self.delay = delay
        self.sleep = sleep
        self.opener = opener

    def __call__(self, url: str, binary: bool = False) -> Any:
        if urllib.parse.urlparse(url).scheme not in ("http", "https"):
            raise WorkerError(f"only http(s) URLs are fetched: {url}")
        agent = USER_AGENT
        contact = os.environ.get("CUTROOM_STOCK_CONTACT")
        if contact:
            agent = f"{USER_AGENT} {contact}"
        for _ in range(MAX_ATTEMPTS):
            self.sleep(self.delay * (BINARY_DELAY_FACTOR if binary else 1.0))
            try:
                with self.opener(urllib.request.Request(url, headers={"User-Agent": agent}), timeout=300) as response:
                    data = response.read()
            except urllib.error.HTTPError as exc:
                if exc.code == 429:
                    wait = BACKOFF_SECONDS
                    retry_after = exc.headers.get("Retry-After") if exc.headers else None
                    if retry_after and retry_after.isdigit():
                        wait = max(wait, float(retry_after))
                    say(f"HTTP 429 (rate limited), waiting {wait:.0f}s")
                    self.sleep(wait)
                    continue
                raise WorkerError(f"HTTP {exc.code} for {url}") from exc
            except urllib.error.URLError as exc:
                raise WorkerError(f"cannot reach {url}: {exc.reason}") from exc
            if binary:
                return data
            try:
                return json.loads(data)
            except ValueError as exc:
                raise WorkerError(f"not JSON from {url}") from exc
        raise WorkerError("gave up after repeated rate limiting")


# ----------------------------------------------------------------------------- credits


def credits_path(directory: str) -> str:
    return os.path.join(directory, "credits.json")


def load_credits(directory: str) -> dict[str, dict[str, Any]]:
    path = credits_path(directory)
    if not os.path.exists(path):
        return {}
    try:
        with open(path, encoding="utf-8") as handle:
            data = json.load(handle)
    except ValueError as exc:
        raise WorkerError(f"credits file is not valid JSON: {path}") from exc
    if not isinstance(data, dict):
        raise WorkerError(f"credits file is not a JSON object: {path}")
    return data


def save_credits(directory: str, credits: dict[str, dict[str, Any]]) -> None:
    path = credits_path(directory)
    tmp = path + ".part"
    with open(tmp, "w", encoding="utf-8") as handle:
        json.dump(credits, handle, indent=1, ensure_ascii=False)
    os.replace(tmp, path)


def check_key(key: str) -> str:
    if not KEY_RE.fullmatch(key) or ".." in key:
        raise WorkerError(f"bad key {key!r}: use letters, digits, '_', '-' and '.' only")
    return key


def check_licence(licence: str) -> None:
    if not any(word in licence.lower() for word in FREE_LICENCES):
        warn(f"licence {licence!r} is not public domain or CC0: check its terms and credit the author")


# ----------------------------------------------------------------------------- Commons


def commons_url(**params: Any) -> str:
    params.update(format="json", action="query")
    return COMMONS_API + "?" + urllib.parse.urlencode(params)


def parse_pages(result: dict[str, Any]) -> list[dict[str, Any]]:
    """Flatten a Commons imageinfo reply into plain dicts, in search order."""
    pages = result.get("query", {}).get("pages", {}).values()
    out: list[dict[str, Any]] = []
    for page in sorted(pages, key=lambda p: p.get("index", 99)):
        if "imageinfo" not in page:
            say(f"missing imageinfo: {page.get('title', '?')}")
            continue
        info = page["imageinfo"][0]
        meta = info.get("extmetadata", {})
        out.append(
            {
                "title": page["title"],
                "lic": meta.get("LicenseShortName", {}).get("value", "?"),
                "w": info.get("width", 0),
                "h": info.get("height", 0),
                "mime": info.get("mime", ""),
                "url": info.get("url", ""),
                "thumb": info.get("thumburl"),
                "size": info.get("size", 0),
                "page": info.get("descriptionurl", ""),
                "artist": re.sub("<[^>]+>", "", meta.get("Artist", {}).get("value", ""))[:160].strip(),
                "dur": info.get("duration"),
            }
        )
    return out


def search(fetch: Fetch, query: str, kind: str, limit: int) -> list[str]:
    text = query if kind == "any" else f"{query} filetype:{kind}"
    result = fetch(
        commons_url(generator="search", gsrsearch=text, gsrnamespace=6, gsrlimit=limit, prop="imageinfo", iiprop=IMAGEINFO),
        False,
    )
    return [
        f"{i['lic'][:14]:14s} {i['w']}x{i['h']} {i['size'] // 1000}KB {i['dur'] or ''} {i['title']}"
        for i in parse_pages(result)
    ]


def probe(path: str) -> dict[str, Any]:
    """Width, height and duration through ffprobe; empty when it is missing or cannot read the file."""
    exe = shutil.which("ffprobe")
    if exe is None:
        return {}
    try:
        proc = subprocess.run(
            [exe, "-v", "error", "-select_streams", "v:0", "-show_entries", "stream=width,height:format=duration", "-of", "json", path],
            capture_output=True,
            text=True,
            timeout=60,
            check=True,
        )
        data = json.loads(proc.stdout)
        found: dict[str, Any] = {"width": data["streams"][0]["width"], "height": data["streams"][0]["height"]}
        if "duration" in data.get("format", {}):
            found["duration"] = round(float(data["format"]["duration"]), 2)
        return found
    except (subprocess.SubprocessError, ValueError, KeyError, IndexError, OSError):
        return {}


def write_download(directory: str, name: str, data: bytes, force: bool) -> str:
    dst = os.path.join(directory, name)
    with Output(dst, force) as out, open(out.part, "wb") as handle:
        handle.write(data)
    return dst


def get(fetch: Fetch, directory: str, key: str, title: str, max_mb: float, force: bool) -> str:
    check_key(key)
    if not title.startswith("File:"):
        raise WorkerError('the title must look like "File:Name.ext"')
    credits = load_credits(directory)
    if key in credits and not force:
        raise WorkerError(f"key {key!r} already has a credits entry (use --force to replace it)")
    pages = parse_pages(fetch(commons_url(titles=title, prop="imageinfo", iiprop=IMAGEINFO, iiurlwidth=1920), False))
    if not pages:
        raise WorkerError(f"nothing found for {title}")
    info = pages[0]
    mime = info["mime"]
    video = mime.startswith("video") or mime == "application/ogg"
    ext = EXTENSIONS.get(mime)
    if ext is None:
        raise WorkerError(f"unsupported file type {mime!r}")
    if mime == "image/tiff" and not info["thumb"]:
        raise WorkerError("TIFF without a thumbnail is not supported")
    if video and info["size"] > max_mb * 1e6:
        raise WorkerError(f"video is {info['size'] / 1e6:.0f} MB, above --max-mb {max_mb:g}")
    url = info["url"] if (video or not info["thumb"]) else info["thumb"]
    check_licence(info["lic"])
    os.makedirs(directory, exist_ok=True)
    dst = write_download(directory, f"{key}.{ext}", fetch(url, True), force)
    entry: dict[str, Any] = {
        "title": info["title"],
        "page": info["page"],
        "lic": info["lic"],
        "artist": info["artist"],
        "file": os.path.basename(dst),
        "mime": mime,
        "url": url,
        "size": os.path.getsize(dst),
        "src_w": info["w"],
        "src_h": info["h"],
    }
    found = probe(dst)
    if found:
        entry["width"], entry["height"] = found["width"], found["height"]
        if video and "duration" in found:
            entry["duration"] = found["duration"]
    credits[key] = entry
    save_credits(directory, credits)
    return dst


def getdirect(fetch: Fetch, directory: str, key: str, url: str, meta: dict[str, str], force: bool) -> str:
    check_key(key)
    credits = load_credits(directory)
    if key in credits and not force:
        raise WorkerError(f"key {key!r} already has a credits entry (use --force to replace it)")
    ext = os.path.splitext(urllib.parse.urlparse(url).path)[1].lower()
    if not re.fullmatch(r"\.[a-z0-9]{1,5}", ext or ""):
        ext = ".bin"
    check_licence(meta["lic"])
    os.makedirs(directory, exist_ok=True)
    dst = write_download(directory, f"{key}{ext}", fetch(url, True), force)
    entry: dict[str, Any] = {
        "title": meta["title"],
        "page": meta["page"],
        "lic": meta["lic"],
        "artist": meta["artist"],
        "file": os.path.basename(dst),
        "url": url,
        "size": os.path.getsize(dst),
    }
    found = probe(dst)
    if found:
        entry["width"], entry["height"] = found["width"], found["height"]
        if ext not in (".jpg", ".jpeg", ".png") and "duration" in found:
            entry["duration"] = found["duration"]
    credits[key] = entry
    save_credits(directory, credits)
    return dst


def set_fields(directory: str, key: str, assignments: Sequence[str]) -> str:
    credits = load_credits(directory)
    if key not in credits:
        raise WorkerError(f"no credits entry named {key!r}")
    if not assignments:
        raise WorkerError("give at least one FIELD=VALUE")
    for item in assignments:
        field, sep, raw = item.partition("=")
        if not sep or not field:
            raise WorkerError(f"bad assignment {item!r}: expected FIELD=VALUE")
        try:
            value: Any = json.loads(raw)
        except ValueError:
            value = raw
        credits[key][field] = value
    save_credits(directory, credits)
    return credits_path(directory)


def wikigrep(fetch: Fetch, page: str, pattern: str, context: int, limit: int = 3) -> list[str]:
    try:
        rx = re.compile(pattern)
    except re.error as exc:
        raise WorkerError(f"bad regular expression: {exc}") from exc
    url = WIKIPEDIA_API + "?" + urllib.parse.urlencode(
        {"action": "query", "prop": "extracts", "explaintext": 1, "titles": page, "format": "json", "redirects": 1}
    )
    result = fetch(url, False)
    pages = list(result.get("query", {}).get("pages", {}).values())
    text = pages[0].get("extract", "") if pages else ""
    out: list[str] = []
    for match in rx.finditer(text):
        out.append("..." + text[max(0, match.start() - context) : match.end() + context].replace("\n", " ") + "...")
        if len(out) >= limit:
            break
    return out


# ----------------------------------------------------------------------------- command line


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("stock", "Polite Wikimedia Commons / direct-URL fetch with licence and credits bookkeeping.")
    p.add_argument("action", choices=ACTIONS, help="search QUERY | get KEY TITLE | getdirect KEY URL | set KEY FIELD=VALUE... | wikigrep PAGE REGEX")
    p.add_argument("args", nargs="*", help="the arguments of the action")
    p.add_argument("--dir", default="stock", help="download directory; credits.json is kept next to the files")
    p.add_argument("--kind", choices=KINDS, default="bitmap", help="search: kind of file")
    p.add_argument("--limit", type=int, default=20, help="search: number of candidates")
    p.add_argument("--max-mb", type=float, default=120.0, help="get: refuse videos larger than this")
    p.add_argument("--page", help="getdirect: page the file comes from")
    p.add_argument("--licence", help="getdirect: licence name")
    p.add_argument("--artist", help="getdirect: author or credit line")
    p.add_argument("--title", help="getdirect: title of the work")
    p.add_argument("--context", type=int, default=110, help="wikigrep: characters of context around a match")
    p.add_argument("--delay", type=float, default=4.0, help="seconds waited before every request (downloads wait three times as long)")
    p.add_argument("--force", action="store_true", help="replace an existing file and credits entry")
    return p


def run(a: argparse.Namespace, fetch: Fetch) -> str:
    """Run the action; returns the text of the final `done` line."""
    rest: list[str] = list(a.args)

    def need_args(count: int, usage: str) -> None:
        if len(rest) < count:
            raise WorkerError(f"usage: stock {usage}")

    if a.action == "search":
        need_args(1, "search QUERY")
        lines = search(fetch, rest[0], a.kind, a.limit)
        for line in lines:
            print(line, flush=True)
        say(f"{len(lines)} candidate(s)")
        return "search"
    if a.action == "get":
        need_args(2, 'get KEY "File:Name.ext"')
        return get(fetch, a.dir, rest[0], rest[1], a.max_mb, a.force)
    if a.action == "getdirect":
        need_args(2, "getdirect KEY URL --page P --licence L --artist A --title T")
        meta = {"page": a.page, "lic": a.licence, "artist": a.artist, "title": a.title}
        missing = [name for name, value in meta.items() if not value]
        if missing:
            raise WorkerError("getdirect needs --page, --licence, --artist and --title")
        return getdirect(fetch, a.dir, rest[0], rest[1], {k: str(v) for k, v in meta.items()}, a.force)
    if a.action == "set":
        need_args(2, "set KEY FIELD=VALUE...")
        return set_fields(a.dir, rest[0], rest[1:])
    need_args(2, "wikigrep PAGE REGEX")
    lines = wikigrep(fetch, rest[0], rest[1], a.context)
    for line in lines:
        print(line, flush=True)
    if not lines:
        say(f"no match in {rest[0]}")
    return "wikigrep"


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    if a.delay < 0:
        raise WorkerError("--delay must not be negative")
    result = run(a, Fetcher(delay=a.delay))
    sys.stdout.flush()
    return finish(result)


if __name__ == "__main__":
    run_worker(main)
