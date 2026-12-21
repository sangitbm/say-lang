#!/usr/bin/env python3
"""Golden-style HTTP integration test for the Say VM built-in HTTP server."""
import argparse
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

EXPECTED_SEC_HEADERS = {
    "X-Content-Type-Options": "nosniff",
    "X-Frame-Options": "DENY",
    "Content-Security-Policy": "default-src 'self'",
    "Referrer-Policy": "no-referrer",
}


def wait_for_server(port: int, timeout: float = 5.0) -> None:
    deadline = time.time() + timeout
    url = f"http://127.0.0.1:{port}/"
    while time.time() < deadline:
        try:
            with urllib.request.urlopen(url, timeout=0.5) as resp:
                resp.read()
                return
        except Exception:
            time.sleep(0.05)
    raise RuntimeError(f"Server did not start on port {port} within {timeout}s")


def req(url: str, data: bytes | None = None, headers: dict | None = None):
    r = urllib.request.Request(url, data=data, headers=headers or {})
    try:
        with urllib.request.urlopen(r, timeout=3.0) as resp:
            return resp.status, dict(resp.headers.items()), resp.read().decode("utf-8")
    except urllib.error.HTTPError as e:
        return e.code, dict(e.headers.items()), e.read().decode("utf-8")


def check_sec_headers(hdrs: dict, label: str) -> None:
    lower = {k.lower(): v for k, v in hdrs.items()}
    for k, expected in EXPECTED_SEC_HEADERS.items():
        got = lower.get(k.lower())
        assert got == expected, f"{label}: header {k}={got!r}, expected {expected!r}"


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True, help="Path to Say binary")
    ap.add_argument("--port", type=int, default=18080)
    args = ap.parse_args()

    # Build a temp server script based on examples/server_demo.say + an error route
    script = f"""keep products = [
    {{ id: 1, name: "Linen Overshirt", price: 3200 }},
    {{ id: 2, name: "Raw Selvedge Denim", price: 4800 }}
]

on get "/":
    give back "<h1>Say 0.6.0 Backend</h1><p>Try <a href=\\"/api/products\\">/api/products</a></p>"

on get "/api/products":
    give back to json products

on post "/api/echo":
    give back request_body

on get "/boom":
    set bad = 10 / 0
    give back "unreachable"

serve on port {args.port}
"""
    with tempfile.NamedTemporaryFile("w", suffix=".say", delete=False, encoding="utf-8") as tf:
        tf.write(script)
        script_path = tf.name

    proc = subprocess.Popen(
        [args.bin, "--safe", "--allow-net", "run", script_path],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        wait_for_server(args.port)
        base = f"http://127.0.0.1:{args.port}"

        # 1. GET /
        st, hdrs, body = req(f"{base}/")
        assert st == 200, f"GET /: expected 200, got {st}"
        assert "<h1>Say 0.6.0 Backend</h1>" in body, f"GET /: bad body {body!r}"
        assert "text/html" in hdrs.get("Content-Type", ""), f"GET /: bad ctype {hdrs.get('Content-Type')}"
        check_sec_headers(hdrs, "GET /")
        print("  PASS  GET / (200, text/html, security headers)")

        # 2. GET /api/products
        st, hdrs, body = req(f"{base}/api/products")
        assert st == 200, f"GET /api/products: expected 200, got {st}"
        assert '"Linen Overshirt"' in body and '"Raw Selvedge Denim"' in body, f"bad body {body!r}"
        assert "application/json" in hdrs.get("Content-Type", ""), f"bad ctype {hdrs.get('Content-Type')}"
        check_sec_headers(hdrs, "GET /api/products")
        print("  PASS  GET /api/products (200, application/json, security headers)")

        # 3. POST /api/echo
        payload = b'{"hello":"say"}'
        st, hdrs, body = req(f"{base}/api/echo", data=payload, headers={"Content-Type": "application/json"})
        assert st == 200, f"POST /api/echo: expected 200, got {st}"
        assert body == '{"hello":"say"}', f"POST /api/echo: expected echo, got {body!r}"
        check_sec_headers(hdrs, "POST /api/echo")
        print("  PASS  POST /api/echo (200, echoed body, security headers)")

        # 4. GET /boom -> 500 without crashing server
        st, hdrs, body = req(f"{base}/boom")
        assert st == 500, f"GET /boom: expected 500, got {st}"
        assert "error" in body, f"GET /boom: expected error JSON, got {body!r}"
        check_sec_headers(hdrs, "GET /boom")
        print("  PASS  GET /boom (500, server stays alive)")

        # 5. Server still alive after 500!
        st, hdrs, body = req(f"{base}/api/products")
        assert st == 200 and '"Linen Overshirt"' in body, f"Post-500 GET failed: {st} {body!r}"
        print("  PASS  POST-500 health check (200)")

        # 6. GET /missing -> 404
        st, hdrs, body = req(f"{base}/missing")
        assert st == 404, f"GET /missing: expected 404, got {st}"
        check_sec_headers(hdrs, "GET /missing")
        print("  PASS  GET /missing (404, security headers)")

        print("HTTP tests: 6/6 passed.")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
        if os.path.exists(script_path):
            os.unlink(script_path)


if __name__ == "__main__":
    main()
