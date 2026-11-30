"""dropbox: filename safety, no overwrite, no traversal, and a real upload on 127.0.0.1."""

import http.client
import json
import os
import threading
import urllib.parse

import dropbox
import pytest


@pytest.mark.parametrize("name", ["clip.mp4", "IMG 0001 (1).MOV", "a-b_c.jpeg", "photo.HEIC", "x.m4v", "u.png"])
def test_good_names(name):
    assert dropbox.safe_name(name) == name


@pytest.mark.parametrize(
    "name",
    [
        "",
        "../evil.mp4",
        "..\\evil.mp4",
        "/etc/passwd.mp4",
        "a/b.mp4",
        ".hidden.mp4",
        "..mp4",
        "clip.exe",
        "clip.mp4.exe",
        "clip",
        "clip.sh",
        " clip.mp4",
        "clip.mp4 ",
        "cl\0ip.mp4",
        "a" * 200 + ".mp4",
        "x.mp4.part",
        "a;b.mp4",
        "a%2Fb.mp4",
        "a\nb.mp4",
    ],
)
def test_bad_names(name):
    assert dropbox.safe_name(name) is None


@pytest.fixture
def server(tmp_path):
    box = tmp_path / "box"
    box.mkdir()
    srv = dropbox.make_server(str(box), "127.0.0.1", 0, max_bytes=5000, quiet=True)
    thread = threading.Thread(target=srv.serve_forever, daemon=True)
    thread.start()
    yield srv, box
    srv.shutdown()
    srv.server_close()
    thread.join(5)


def request(srv, method, path, body=None):
    conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=10)
    conn.request(method, path, body=body)
    resp = conn.getresponse()
    data = resp.read()
    conn.close()
    return resp.status, data


def put(srv, name, data, **extra):
    query = urllib.parse.urlencode({"name": name, **extra})
    return request(srv, "POST", "/put?" + query, body=data)


def test_binds_only_where_asked(server):
    srv, _ = server
    assert srv.server_address[0] == "127.0.0.1"
    assert srv.server_address[1] != 0


def test_serves_the_page_and_lists_files(server):
    srv, box = server
    status, body = request(srv, "GET", "/")
    assert status == 200
    assert b"<input type=file" in body
    assert request(srv, "GET", "/nothing")[0] == 404
    (box / "a.mp4").write_bytes(b"12345")
    (box / "b.mp4.part").write_bytes(b"1")
    (box / "sub").mkdir()
    status, body = request(srv, "GET", "/have")
    assert status == 200
    assert json.loads(body) == {"a.mp4": 5}


def test_upload_end_to_end(server):
    srv, box = server
    status, body = put(srv, "My Clip (1).mp4", b"x" * 3000, mtime="1700000000000")
    assert (status, body) == (200, b"ok")
    target = box / "My Clip (1).mp4"
    assert target.read_bytes() == b"x" * 3000
    assert int(target.stat().st_mtime) == 1700000000
    assert os.listdir(box) == ["My Clip (1).mp4"], "no temporary files may remain"
    assert json.loads(request(srv, "GET", "/have")[1]) == {"My Clip (1).mp4": 3000}


def test_existing_file_is_never_overwritten(server):
    srv, box = server
    (box / "keep.mp4").write_bytes(b"original")
    assert put(srv, "keep.mp4", b"replacement")[0] == 409
    assert (box / "keep.mp4").read_bytes() == b"original"
    assert put(srv, "new.mp4", b"1")[0] == 200
    assert put(srv, "new.mp4", b"2")[0] == 409
    assert (box / "new.mp4").read_bytes() == b"1"
    assert sorted(os.listdir(box)) == ["keep.mp4", "new.mp4"]


@pytest.mark.parametrize("name", ["../escape.mp4", "..%2Fescape.mp4", "/tmp/abs.mp4", "a/b.mp4", "bad.exe", ".dot.mp4", ""])
def test_traversal_and_bad_names_are_refused(server, name):
    srv, box = server
    before = set(os.listdir(box.parent))
    assert put(srv, name, b"data")[0] == 400
    assert os.listdir(box) == []
    assert set(os.listdir(box.parent)) == before


def test_raw_path_traversal_in_the_url_is_not_a_route(server):
    srv, box = server
    assert request(srv, "POST", "/../put?name=x.mp4", body=b"d")[0] == 404
    assert os.listdir(box) == []


def test_missing_length_and_oversize(server):
    srv, box = server
    assert put(srv, "big.mp4", b"x" * 6000)[0] == 413
    assert put(srv, "empty.mp4", b"")[0] == 400
    conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=10)
    conn.putrequest("POST", "/put?name=nolen.mp4")
    conn.endheaders()
    assert conn.getresponse().status == 400
    conn.close()
    assert os.listdir(box) == []


def test_short_upload_leaves_nothing(server):
    srv, box = server
    conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=10)
    conn.putrequest("POST", "/put?name=cut.mp4")
    conn.putheader("Content-Length", "1000")
    conn.endheaders()
    conn.send(b"only a little")
    conn.sock.shutdown(1)  # half-close: the server sees the end of the body
    assert conn.getresponse().status == 400
    conn.close()
    assert os.listdir(box) == []


def test_main_rejects_bad_port(tmp_path):
    with pytest.raises(dropbox.WorkerError):
        dropbox.main(["--dir", str(tmp_path), "--port", "70000"])
