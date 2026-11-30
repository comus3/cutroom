"""stock bookkeeping with an injected fetch function: no network."""

import io
import json
import os
import urllib.error

import pytest
import stock
from _common import WorkerError


def commons_reply(title="File:Cat.jpg", mime="image/jpeg", lic="CC0", size=1000, thumb="https://x/thumb.jpg"):
    return {
        "query": {
            "pages": {
                "1": {
                    "title": title,
                    "index": 1,
                    "imageinfo": [
                        {
                            "url": "https://x/orig",
                            "thumburl": thumb,
                            "width": 4000,
                            "height": 3000,
                            "size": size,
                            "mime": mime,
                            "descriptionurl": "https://commons/page",
                            "duration": 12.5 if mime.startswith("video") else None,
                            "extmetadata": {
                                "LicenseShortName": {"value": lic},
                                "Artist": {"value": '<a href="u">Jane</a> Doe'},
                            },
                        }
                    ],
                }
            }
        }
    }


class FakeFetch:
    def __init__(self, reply=None):
        self.reply = reply or commons_reply()
        self.calls = []

    def __call__(self, url, binary):
        self.calls.append((url, binary))
        return b"BINARYDATA" if binary else self.reply


@pytest.fixture(autouse=True)
def no_ffprobe(monkeypatch):
    monkeypatch.setattr(stock, "probe", lambda path: {"width": 1920, "height": 1080})


def test_get_downloads_thumbnail_and_records_credits(tmp_path):
    fetch = FakeFetch()
    dst = stock.get(fetch, str(tmp_path), "cat", "File:Cat.jpg", 100, False)
    assert dst == str(tmp_path / "cat.jpg")
    assert (tmp_path / "cat.jpg").read_bytes() == b"BINARYDATA"
    assert fetch.calls[1] == ("https://x/thumb.jpg", True)
    entry = json.loads((tmp_path / "credits.json").read_text())["cat"]
    assert entry["lic"] == "CC0"
    assert entry["artist"] == "Jane Doe"
    assert entry["page"] == "https://commons/page"
    assert entry["file"] == "cat.jpg"
    assert entry["width"] == 1920
    assert entry["src_w"] == 4000
    assert not [n for n in os.listdir(tmp_path) if ".part" in n]


def test_get_refuses_an_existing_key_unless_forced(tmp_path):
    fetch = FakeFetch()
    stock.get(fetch, str(tmp_path), "cat", "File:Cat.jpg", 100, False)
    with pytest.raises(WorkerError, match="already has a credits entry"):
        stock.get(fetch, str(tmp_path), "cat", "File:Cat.jpg", 100, False)
    stock.get(fetch, str(tmp_path), "cat", "File:Cat.jpg", 100, True)


def test_get_refuses_an_existing_file_without_credits(tmp_path):
    (tmp_path / "cat.jpg").write_bytes(b"mine")
    with pytest.raises(WorkerError, match="--force"):
        stock.get(FakeFetch(), str(tmp_path), "cat", "File:Cat.jpg", 100, False)
    assert (tmp_path / "cat.jpg").read_bytes() == b"mine"


def test_get_video_uses_original_and_respects_size_limit(tmp_path):
    reply = commons_reply("File:Clip.webm", "video/webm", "Public domain", size=50_000_000, thumb=None)
    fetch = FakeFetch(reply)
    with pytest.raises(WorkerError, match="above --max-mb"):
        stock.get(fetch, str(tmp_path), "clip", "File:Clip.webm", 10, False)
    stock.get(fetch, str(tmp_path), "clip", "File:Clip.webm", 100, False)
    assert fetch.calls[-1] == ("https://x/orig", True)
    assert (tmp_path / "clip.webm").exists()


@pytest.mark.parametrize("key", ["", "../x", "a/b", ".hidden", "a b", "x" * 200, "a..b"])
def test_keys_cannot_escape_the_directory(tmp_path, key):
    with pytest.raises(WorkerError, match="bad key"):
        stock.get(FakeFetch(), str(tmp_path), key, "File:Cat.jpg", 100, False)
    assert os.listdir(tmp_path) == []


def test_get_needs_a_file_title_and_a_known_type(tmp_path):
    with pytest.raises(WorkerError, match="File:"):
        stock.get(FakeFetch(), str(tmp_path), "k", "Cat.jpg", 100, False)
    with pytest.raises(WorkerError, match="unsupported"):
        stock.get(FakeFetch(commons_reply(mime="application/pdf")), str(tmp_path), "k", "File:X.pdf", 100, False)


def test_non_free_licence_warns(tmp_path, capsys):
    stock.get(FakeFetch(commons_reply(lic="CC BY-SA 4.0")), str(tmp_path), "k", "File:X.jpg", 100, False)
    assert "not public domain or CC0" in capsys.readouterr().err


def test_getdirect_records_given_metadata(tmp_path):
    fetch = FakeFetch()
    meta = {"page": "https://nasa/p", "lic": "Public domain", "artist": "NASA", "title": "Launch"}
    dst = stock.getdirect(fetch, str(tmp_path), "launch", "https://nasa/files/launch.MP4?x=1", meta, False)
    assert dst.endswith("launch.mp4")
    entry = json.loads((tmp_path / "credits.json").read_text())["launch"]
    assert entry["artist"] == "NASA"
    assert entry["url"].startswith("https://nasa/")
    with pytest.raises(WorkerError, match="already has"):
        stock.getdirect(fetch, str(tmp_path), "launch", "https://nasa/files/launch.mp4", meta, False)


def test_set_edits_fields_with_json_values(tmp_path):
    stock.get(FakeFetch(), str(tmp_path), "cat", "File:Cat.jpg", 100, False)
    path = stock.set_fields(str(tmp_path), "cat", ["shows=a cat", "rating=5", 'tags=["a","b"]'])
    with open(path) as handle:
        entry = json.load(handle)["cat"]
    assert entry["shows"] == "a cat"
    assert entry["rating"] == 5
    assert entry["tags"] == ["a", "b"]
    with pytest.raises(WorkerError, match="no credits entry"):
        stock.set_fields(str(tmp_path), "dog", ["a=1"])
    with pytest.raises(WorkerError, match="FIELD=VALUE"):
        stock.set_fields(str(tmp_path), "cat", ["oops"])


def test_search_formats_candidates():
    fetch = FakeFetch()
    lines = stock.search(fetch, "a cat", "video", 5)
    assert len(lines) == 1
    assert "File:Cat.jpg" in lines[0]
    assert "CC0" in lines[0]
    url = fetch.calls[0][0]
    assert "filetype%3Avideo" in url
    assert "gsrlimit=5" in url
    stock.search(fetch, "a cat", "any", 5)
    assert "filetype" not in fetch.calls[1][0]


def test_wikigrep_prints_context():
    reply = {"query": {"pages": {"7": {"extract": "The quick brown fox jumps over the lazy dog. " * 5}}}}
    lines = stock.wikigrep(FakeFetch(reply), "Fox", "brown fox", 10)
    assert len(lines) == 3
    assert "quick brown fox jumps" in lines[0]
    with pytest.raises(WorkerError, match="regular expression"):
        stock.wikigrep(FakeFetch(reply), "Fox", "(", 10)


def test_cli_runs_search_through_main(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(stock, "Fetcher", lambda delay: FakeFetch())
    assert stock.main(["search", "cat", "--dir", str(tmp_path)]) == 0
    out = capsys.readouterr().out.strip().splitlines()
    assert "File:Cat.jpg" in out[0]
    assert out[-1] == "done search"
    with pytest.raises(WorkerError, match="usage: stock get"):
        stock.main(["get", "onlykey", "--dir", str(tmp_path)])
    with pytest.raises(WorkerError, match="getdirect needs"):
        stock.main(["getdirect", "k", "https://x/y.jpg", "--dir", str(tmp_path)])


# ---- the real fetcher, with an injected opener and sleeper


class Response(io.BytesIO):
    def __enter__(self):
        return self

    def __exit__(self, *args):
        return False


def test_fetcher_is_polite_and_generic(monkeypatch):
    monkeypatch.delenv("CUTROOM_STOCK_CONTACT", raising=False)
    sleeps, seen = [], []

    def opener(request, timeout):
        seen.append(request)
        return Response(b'{"ok": 1}')

    fetch = stock.Fetcher(delay=2.0, sleep=sleeps.append, opener=opener)
    assert fetch("https://example.org/a", False) == {"ok": 1}
    assert sleeps == [2.0]
    agent = seen[0].get_header("User-agent")
    assert agent == stock.USER_AGENT
    assert "@" not in agent
    assert "/home" not in agent
    fetch("https://example.org/b", True)
    assert sleeps[-1] == 6.0  # downloads wait three times as long


def test_fetcher_backs_off_on_429_then_succeeds():
    sleeps, attempts = [], []

    def opener(request, timeout):
        attempts.append(1)
        if len(attempts) < 3:
            raise urllib.error.HTTPError(request.full_url, 429, "slow down", {"Retry-After": "90"}, None)
        return Response(b"{}")

    fetch = stock.Fetcher(delay=1.0, sleep=sleeps.append, opener=opener)
    assert fetch("https://example.org/", False) == {}
    assert len(attempts) == 3
    assert 90.0 in sleeps


def test_fetcher_gives_up_and_rejects_odd_urls():
    def always_429(request, timeout):
        raise urllib.error.HTTPError(request.full_url, 429, "no", {}, None)

    fetch = stock.Fetcher(delay=0, sleep=lambda s: None, opener=always_429)
    with pytest.raises(WorkerError, match="gave up"):
        fetch("https://example.org/", False)
    with pytest.raises(WorkerError, match="only http"):
        fetch("file:///etc/passwd", True)
    with pytest.raises(WorkerError, match="only http"):
        fetch("ftp://example.org/x", True)

    def not_found(request, timeout):
        raise urllib.error.HTTPError(request.full_url, 404, "no", {}, None)

    with pytest.raises(WorkerError, match="HTTP 404"):
        stock.Fetcher(delay=0, sleep=lambda s: None, opener=not_found)("https://example.org/", False)
