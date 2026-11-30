"""dropbox: a LAN drop box so a phone browser can send rushes to a folder.

Serves one page on the local network: pick files, each is streamed raw into --dir. Safety properties:
file names are checked against an allow-list pattern and a fixed set of media extensions (no path
separators, no hidden or dot-only names), an existing file is never overwritten (HTTP 409), uploads
are written to a temporary name and moved into place only when complete, and the size is capped.
There is no authentication: run it only on a network you trust, and stop it when you are done.
"""

from __future__ import annotations

import argparse
import contextlib
import http.server
import json
import os
import re
import secrets
import signal
import socketserver
import sys
import urllib.parse
from collections.abc import Sequence
from typing import Any

from _common import WorkerError, finish, make_parser, parse_args, run_worker, say

NAME_RE = re.compile(r"[\w .()\-]{1,120}\.(mp4|mov|mts|m4v|mkv|webm|jpg|jpeg|png|heic)", re.IGNORECASE)
PAGE = b"""<!doctype html><meta charset=utf-8><meta name=viewport content="width=device-width,initial-scale=1">
<title>Rushes drop</title><style>body{font:18px sans-serif;margin:20px;background:#111;color:#eee}
input,button{font:inherit;padding:14px;margin:10px 0;width:100%}li{margin:4px 0;font-size:14px}.ok{color:#5d5}.bad{color:#f55}</style>
<h2>Drop the rushes</h2><p>Pick every clip (multi-select), then keep this page open and the screen on.</p>
<input type=file id=f multiple accept="video/*,image/*"><div id=s></div><ul id=l></ul>
<script>
f.onchange=async()=>{const files=[...f.files];let done=0;
 const have=await (await fetch('/have')).json();
 for(const x of files){const li=document.createElement('li');l.prepend(li);
  if(have[x.name]===x.size){done++;li.textContent=x.name+' already there';li.className='ok';continue}
  li.textContent=x.name+' ...';s.textContent=`${done}/${files.length} sent, uploading ${x.name} (${(x.size/1e6|0)} MB)`;
  try{const r=await fetch('/put?name='+encodeURIComponent(x.name)+'&mtime='+x.lastModified,{method:'POST',body:x});
   if(!r.ok)throw new Error(await r.text());li.textContent=x.name+' ok';li.className='ok';done++}
  catch(e){li.textContent=x.name+' FAILED '+e;li.className='bad'}}
 s.textContent=`Finished: ${done}/${files.length} received`+(done<files.length?' - pick the files again to retry the failed ones':'')}
</script>"""


def safe_name(raw: str) -> str | None:
    """The upload name if it is a plain allowed file name, else None."""
    if raw != os.path.basename(raw) or "/" in raw or "\\" in raw or "\0" in raw:
        return None
    if raw != raw.strip() or raw.startswith(".") or not NAME_RE.fullmatch(raw):
        return None
    return raw


class Handler(http.server.BaseHTTPRequestHandler):
    directory = "."
    max_bytes = 8 * 1024**3
    quiet = False

    def log_message(self, format: str, *args: Any) -> None:
        pass

    def reply(self, status: int, body: bytes = b"", content_type: str = "text/plain") -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def do_GET(self) -> None:
        path = urllib.parse.urlparse(self.path).path
        if path == "/have":
            have = {}
            for name in os.listdir(self.directory):
                full = os.path.join(self.directory, name)
                if name.endswith(".part") or not os.path.isfile(full):
                    continue
                have[name] = os.path.getsize(full)
            self.reply(200, json.dumps(have).encode(), "application/json")
        elif path == "/":
            self.reply(200, PAGE, "text/html")
        else:
            self.reply(404, b"not found")

    def do_POST(self) -> None:
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path != "/put":
            self.reply(404, b"not found")
            return
        query = urllib.parse.parse_qs(parsed.query)
        name = safe_name(query.get("name", [""])[0])
        try:
            length = int(self.headers.get("Content-Length", ""))
        except ValueError:
            length = 0
        if name is None or length <= 0:
            self.reply(400, b"bad name or missing length")
            return
        if length > self.max_bytes:
            self.reply(413, b"too large")
            return
        dst = os.path.join(self.directory, name)
        if os.path.lexists(dst):
            self.reply(409, b"a file with this name already exists")
            return
        part = os.path.join(self.directory, f".{secrets.token_hex(6)}.part")
        got = 0
        problem: tuple[int, bytes] | None = None
        try:
            with open(part, "xb") as handle:
                while got < length:
                    chunk = self.rfile.read(min(1 << 20, length - got))
                    if not chunk:
                        break
                    handle.write(chunk)
                    got += len(chunk)
            if got != length:
                problem = (400, b"short upload")
            else:
                try:
                    os.link(part, dst)  # atomic and never replaces an existing file
                except FileExistsError:
                    problem = (409, b"a file with this name already exists")
        finally:
            with contextlib.suppress(FileNotFoundError):
                os.remove(part)  # removed before any reply, so a client never sees a leftover
        if problem is not None:
            self.reply(*problem)
            return
        with contextlib.suppress(ValueError, OSError):
            stamp = int(query.get("mtime", ["0"])[0]) / 1000
            if stamp > 0:
                os.utime(dst, (stamp, stamp))
        if not self.quiet:
            say(f"received {name} ({length} bytes)")
        self.reply(200, b"ok")


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


def make_server(directory: str, host: str, port: int, max_bytes: int, quiet: bool = False) -> Server:
    handler = type("BoundHandler", (Handler,), {"directory": directory, "max_bytes": max_bytes, "quiet": quiet})
    return Server((host, port), handler)


def build_parser() -> argparse.ArgumentParser:
    p = make_parser("dropbox", "LAN drop box: a phone browser sends files into a folder. Stop it with Ctrl-C or SIGTERM.")
    p.add_argument("--dir", required=True, help="folder that receives the uploads (created if missing)")
    p.add_argument("--port", type=int, default=8765, help="TCP port, 0 = pick a free one")
    p.add_argument("--host", default="0.0.0.0", help="address to bind: 0.0.0.0 = the whole local network, 127.0.0.1 = this machine only")
    p.add_argument("--max-gb", type=float, default=8.0, help="refuse single uploads larger than this")
    return p


def main(argv: Sequence[str] | None = None) -> int:
    a = parse_args(build_parser(), argv)
    if not 0 <= a.port <= 65535:
        raise WorkerError("--port must be between 0 and 65535")
    if a.max_gb <= 0:
        raise WorkerError("--max-gb must be positive")
    os.makedirs(a.dir, exist_ok=True)
    try:
        server = make_server(a.dir, a.host, a.port, int(a.max_gb * 1024**3))
    except OSError as exc:
        raise WorkerError(f"cannot listen on {a.host}:{a.port}: {exc.strerror or exc}") from exc

    def stop(signum: int, frame: Any) -> None:
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, stop)
    host, port = str(server.server_address[0]), int(server.server_address[1])
    say(f"drop box listening on http://{host}:{port}/ into {a.dir}")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    sys.stderr.flush()
    return finish(a.dir)


if __name__ == "__main__":
    # a stop request is a normal end for a server: KeyboardInterrupt inside main() is handled there
    run_worker(main)
