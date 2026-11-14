"""Pages end-to-end encryption in the shipwright-page CLI (Phase 8.5 task N4): the shared vectors
(docs/protocol/pages-vectors.json, also checked by the firmware and Harbor tests), the free-text flag name shared
with the device parser, and encrypted ask / send against a local stub ntfy server."""
import argparse
import base64
import importlib.machinery
import importlib.util
import json
import os
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
CLI = os.path.join(os.path.dirname(HERE), "page", "shipwright-page")
VEC = json.load(open(os.path.join(os.path.dirname(os.path.dirname(HERE)), "docs", "protocol", "pages-vectors.json")))
TOPIC = "sw-0123456789abcdef0123456789abcdef"
KEY_TEXT = VEC["key_b64url"]
KEY = bytes.fromhex(VEC["key_hex"])


def load_cli():
    loader = importlib.machinery.SourceFileLoader("shipwright_page_cli", CLI)
    spec = importlib.util.spec_from_loader(loader.name, loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


page = load_cli()


# ---------------------------------------------------------------- shared vectors
def test_aes_gcm_vectors():
    assert len(VEC["aes_gcm"]) >= 5
    for v in VEC["aes_gcm"]:
        key, nonce, aad, pt = (bytes.fromhex(v[k]) for k in ("key", "nonce", "aad", "pt"))
        want = bytes.fromhex(v["ct"]) + bytes.fromhex(v["tag"])
        sealed = page.gcm_seal(key, nonce, aad, pt)
        assert sealed == want, v["name"]
        assert page.gcm_open(key, nonce, aad, sealed) == pt, v["name"]
        flipped = bytearray(sealed)
        flipped[-1] ^= 1
        assert page.gcm_open(key, nonce, aad, bytes(flipped)) is None, v["name"]
        assert page.gcm_open(key, nonce, aad + b"x", sealed) is None, v["name"]
    assert page.gcm_open(KEY, bytes(12), b"", b"short") is None


def test_matches_the_cryptography_package_on_random_inputs():
    aead = pytest.importorskip("cryptography.hazmat.primitives.ciphers.aead")
    rng = __import__("random").Random(7)
    for n in (0, 1, 15, 16, 17, 31, 32, 100, 1000):
        key, nonce = rng.randbytes(32), rng.randbytes(12)
        aad, pt = rng.randbytes(rng.randrange(0, 40)), rng.randbytes(n)
        assert page.gcm_seal(key, nonce, aad, pt) == aead.AESGCM(key).encrypt(nonce, pt, aad)


def test_base64_and_keys():
    for c in VEC["base64"]:
        assert base64.b64encode(bytes.fromhex(c["hex"])).decode() == c["b64"]
        assert page._b64d(c["b64"]) == bytes.fromhex(c["hex"])
    assert page._b64d("-_8") == bytes([0xFB, 0xFF])  # url-safe, no padding
    for bad in ("Zm 8=", "Zm8===", "Z", "!!!!", "é"):
        assert page._b64d(bad) is None, bad
    for good in VEC["keys"]["valid"]:
        assert len(page.parse_key(good)) == 32, good
    for bad in VEC["keys"]["invalid"]:
        with pytest.raises(page.PageError):
            page.parse_key(bad)
    assert page.parse_key(KEY_TEXT) == KEY


def test_envelope_vectors():
    for e in VEC["envelopes"]:
        aad = e["aad"].encode()
        assert page.seal_envelope(KEY, aad, e["plain"], bytes.fromhex(e["nonce"])) == e["envelope"], e["name"]
        assert page.open_envelope(KEY, aad, e["envelope"]) == json.loads(e["plain"]), e["name"]
    for e in VEC["bad_envelopes"]:
        assert page.open_envelope(KEY, e["aad"].encode(), e["envelope"]) is None, e["name"]
    other = bytes(range(1, 33))
    assert page.open_envelope(other, page.AAD_PAGE, VEC["envelopes"][0]["envelope"]) is None


def test_every_envelope_has_a_fresh_nonce():
    a = json.loads(page.seal_envelope(KEY, page.AAD_PAGE, "{}"))
    b = json.loads(page.seal_envelope(KEY, page.AAD_PAGE, "{}"))
    assert a["n"] != b["n"]


# ---------------------------------------------------------------- one name for the free-text flag
def test_free_text_flag_is_shared_with_the_device_parser():
    flag = VEC["free_text_flag"]
    assert flag == "text"
    cp = VEC["cli_page"]
    a = cp["args"]
    args = argparse.Namespace(title=a["title"], body=a["body"], choices=a["choices"], text=a["text"], thread=a["thread"])
    built = page.build_page(args, "agent")
    assert built[flag] is True
    # byte for byte what the firmware test feeds its parser (firmware/test/test_pages_crypto)
    assert json.dumps(built) == cp["wire"]
    assert json.loads(cp["wire"])[flag] is True
    # without --text the flag is absent, not false
    args.text = False
    assert flag not in page.build_page(args, "agent")


# ---------------------------------------------------------------- against a stub ntfy server
class Stub:
    def __init__(self):
        self.posts = []
        self.replies = []        # message strings served on <topic>-r
        self.on_page = None      # callable(mid, body) -> list of message strings to queue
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
            if self.path == "/" + TOPIC and st.on_page:
                st.replies.extend(st.on_page(mid, body))
            self.send_response(200)
            self.end_headers()
            self.wfile.write(json.dumps({"id": mid, "time": int(time.time()), "event": "message"}).encode())

        def do_GET(self):
            lines = [json.dumps({"event": "open"})]
            if self.path.startswith("/" + TOPIC + "-r/json"):
                for i, r in enumerate(st.replies):
                    lines.append(json.dumps({"id": "r%d" % i, "event": "message", "message": r}))
            self.send_response(200)
            self.end_headers()
            self.wfile.write(("\n".join(lines) + "\n").encode())

    class Quiet(HTTPServer):
        def server_bind(self):
            import socketserver
            socketserver.TCPServer.server_bind(self)
            self.server_name, self.server_port = "127.0.0.1", self.server_address[1]

    srv = Quiet(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    st.base = "http://127.0.0.1:%d" % srv.server_address[1]
    yield st
    srv.shutdown()


def run(stub, *args, key=KEY_TEXT, extra_env=None):
    import subprocess
    env = dict(os.environ, SHIPWRIGHT_PAGE_BASE=stub.base, SHIPWRIGHT_PAGE_TOPIC=TOPIC, SHIPWRIGHT_PAGE_POLL="0.05")
    env.pop("SHIPWRIGHT_PAGE_KEY", None)
    if key:
        env["SHIPWRIGHT_PAGE_KEY"] = key
    env.update(extra_env or {})
    return subprocess.run([sys.executable, CLI] + list(args), capture_output=True, text=True, env=env, timeout=120)


def encrypted_reply(re, payload=None, key=KEY, aad=page.AAD_REPLY):
    body = json.dumps(dict({"v": 1, "re": re, "choice": "yes", "i": 0}, **(payload or {})))
    return page.seal_envelope(key, aad, body)


def test_send_posts_an_envelope_not_the_page(stub):
    r = run(stub, "send", "Build finished", "--body", "all green")
    assert r.returncode == 0, r.stderr
    path, body = stub.posts[0]
    assert path == "/" + TOPIC
    assert "Build finished" not in body and "all green" not in body
    env = json.loads(body)
    assert env["v"] == 2 and set(env) == {"v", "n", "c"}
    inner = page.open_envelope(KEY, page.AAD_PAGE, body)
    assert inner["title"] == "Build finished" and inner["body"] == "all green" and inner["v"] == 1


def test_ask_decrypts_the_encrypted_reply(stub):
    stub.on_page = lambda mid, body: [encrypted_reply(mid)]
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "20")
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == "yes"
    inner = page.open_envelope(KEY, page.AAD_PAGE, stub.posts[0][1])
    assert inner["choices"] == ["yes", "no"]


def test_ask_text_reply_and_json_flag(stub):
    stub.on_page = lambda mid, body: [page.seal_envelope(KEY, page.AAD_REPLY, json.dumps({"v": 1, "re": mid, "text": "ship it"}))]
    r = run(stub, "ask", "What next?", "--text", "--wait", "20", "--json")
    assert r.returncode == 0, r.stderr
    assert json.loads(r.stdout)["text"] == "ship it"
    assert page.open_envelope(KEY, page.AAD_PAGE, stub.posts[0][1])["text"] is True


def test_plaintext_forged_reply_is_ignored_when_a_key_is_set(stub):
    stub.on_page = lambda mid, body: [json.dumps({"v": 1, "re": mid, "choice": "yes", "i": 0})]
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "1")
    assert r.returncode == 2, (r.stdout, r.stderr)  # timed out: the plaintext "yes" did not count
    assert r.stdout.strip() == ""


def test_reply_under_another_key_or_as_a_page_is_ignored(stub):
    other = bytes(range(1, 33))
    stub.on_page = lambda mid, body: [encrypted_reply(mid, key=other), encrypted_reply(mid, aad=page.AAD_PAGE)]
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "1")
    assert r.returncode == 2, (r.stdout, r.stderr)


def test_envelope_for_another_page_is_not_taken(stub):
    stub.on_page = lambda mid, body: [encrypted_reply("somebody-else")]
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "1")
    assert r.returncode == 2


def test_without_a_key_everything_stays_v1(stub):
    stub.on_page = lambda mid, body: [json.dumps({"v": 1, "re": mid, "choice": "no", "i": 1}),
                                      encrypted_reply(mid)]  # an envelope is skipped: no key to open it
    r = run(stub, "ask", "Deploy?", "--choices", "yes,no", "--wait", "20", key=None)
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == "no"
    posted = json.loads(stub.posts[0][1])
    assert posted["v"] == 1 and posted["title"] == "Deploy?"


def test_bad_key_is_a_config_error(stub):
    r = run(stub, "send", "x", key="not-a-key")
    assert r.returncode == 1
    assert "SHIPWRIGHT_PAGE_KEY" in r.stderr
    assert not stub.posts


def test_encrypted_page_size_limit(stub):
    r = run(stub, "send", "x", "--body", "y" * 3100)
    assert r.returncode == 1 and "too long" in r.stderr
    r = run(stub, "send", "x", "--body", "y" * 3100, key=None)
    assert r.returncode == 0, r.stderr
