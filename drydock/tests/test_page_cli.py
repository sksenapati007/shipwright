"""shipwright-page CLI tests (plan 8E) against a local stub ntfy server."""
import json
import os
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
CLI = os.path.join(os.path.dirname(HERE), "page", "shipwright-page")
TOPIC = "0123456789abcdef0123456789abcdef"


class Stub:
    def __init__(self):
        self.posts = []      # (path, body)
        self.gets = []       # path+query
        self.replies = []    # reply bodies served by GET on <topic>-r
        self.reply_for = None  # callable(page_id, page) -> list of reply dicts to queue after a POST
        self.n = 0


@pytest.fixture
def stub():
    st = Stub()

    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_POST(self):
            body = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
            st.n += 1
            mid = "m%d" % st.n
            st.posts.append((self.path, body))
            if self.path == "/" + TOPIC and st.reply_for:
                for r in st.reply_for(mid, json.loads(body)):
                    st.replies.append(r)
            out = json.dumps({"id": mid, "time": int(time.time()), "event": "message"}).encode()
            self.send_response(200)
            self.end_headers()
            self.wfile.write(out)

        def do_GET(self):
            st.gets.append(self.path)
            lines = []
            if self.path.startswith("/" + TOPIC + "-r/json"):
                for i, r in enumerate(st.replies):
                    lines.append(json.dumps({"id": "r%d" % i, "event": "message", "message": json.dumps(r)}))
                lines.insert(0, json.dumps({"event": "open"}))
            self.send_response(200)
            self.end_headers()
            self.wfile.write(("\n".join(lines) + "\n").encode())

    class Quiet(HTTPServer):
        def server_bind(self):  # skip the reverse-DNS lookup HTTPServer does (slow on macOS)
            import socketserver
            socketserver.TCPServer.server_bind(self)
            self.server_name, self.server_port = "127.0.0.1", self.server_address[1]

    srv = Quiet(("127.0.0.1", 0), H)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    st.base = "http://127.0.0.1:%d" % srv.server_address[1]
    yield st
    srv.shutdown()


def run(stub, *args, topic=TOPIC, extra_env=None):
    env = dict(os.environ, SHIPWRIGHT_PAGE_BASE=stub.base, SHIPWRIGHT_PAGE_POLL="0.05")
    env.pop("SHIPWRIGHT_PAGE_TOPIC", None)
    if topic:
        env["SHIPWRIGHT_PAGE_TOPIC"] = topic
    env.update(extra_env or {})
    return subprocess.run([sys.executable, CLI] + list(args), capture_output=True, text=True, env=env, timeout=60)


def test_ask_prints_choice(stub):
    stub.reply_for = lambda pid, page: [{"v": 1, "re": "other", "choice": "no", "i": 1},
                                        {"v": 1, "re": pid, "choice": "yes", "i": 0}]
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "10")
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == "yes"
    path, body = stub.posts[0]
    assert path == "/" + TOPIC
    page = json.loads(body)
    assert page["v"] == 1 and page["title"] == "Deploy?" and page["choices"] == ["yes", "no"]
    assert any(g.startswith("/" + TOPIC + "-r/json?poll=1&since=") for g in stub.gets)


def test_ask_timeout_exit_2(stub):
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "1")
    assert r.returncode == 2
    assert r.stdout == ""
    assert "timed out" in r.stderr


def test_ask_ignores_unrelated_replies_until_timeout(stub):
    stub.reply_for = lambda pid, page: [{"v": 1, "re": "zzz", "choice": "yes", "i": 0}]
    assert run(stub, "ask", "x", "--choices", "a", "--wait", "1").returncode == 2


def test_send_does_not_wait(stub):
    t0 = time.time()
    r = run(stub, "send", "Build done", "--body", "all green")
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == "m1"
    assert time.time() - t0 < 5
    assert stub.gets == []
    page = json.loads(stub.posts[0][1])
    assert page["body"] == "all green" and "choices" not in page and page["from"] == "agent"


def test_thread_field_and_text_reply(stub):
    stub.reply_for = lambda pid, page: [{"v": 1, "re": pid, "thread": page.get("thread"), "text": "ship it"}]
    r = run(stub, "ask", "Next?", "--text", "--thread", "t42", "--wait", "10")
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == "ship it"
    page = json.loads(stub.posts[0][1])
    assert page["thread"] == "t42" and page["text"] is True


def test_json_flag(stub):
    stub.reply_for = lambda pid, page: [{"v": 1, "re": pid, "choice": "yes", "i": 0}]
    r = run(stub, "ask", "x", "--choices", "yes,no", "--json", "--wait", "10")
    assert json.loads(r.stdout)["choice"] == "yes"


def test_wait_for_thread(stub):
    stub.replies = [{"v": 1, "re": "a", "thread": "other", "text": "no"},
                    {"v": 1, "re": "b", "thread": "t1", "text": "continue"}]
    r = run(stub, "wait", "--since", "100", "--thread", "t1", "--wait", "5")
    assert r.returncode == 0 and r.stdout.strip() == "continue"
    assert "since=100" in stub.gets[0]
    assert run(stub, "wait", "--since", "100", "--thread", "none", "--wait", "1").returncode == 2


def test_errors(stub):
    assert run(stub, "send", "x", topic="").returncode == 1
    assert run(stub, "ask", "x", "--wait", "1").returncode == 1  # no choices, no --text
    assert run(stub, "send", "x", "--choices", "a,b,c,d,e").returncode == 1
    assert run(stub, "send", "x" * 5000).returncode == 1
    assert run(stub, "send", "x", extra_env={"SHIPWRIGHT_PAGE_BASE": "http://127.0.0.1:1"}).returncode == 1


def test_default_base_is_ntfy_sh():
    src = open(CLI).read()
    assert '"https://ntfy.sh"' in src
