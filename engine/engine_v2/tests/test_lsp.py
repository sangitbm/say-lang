#!/usr/bin/env python3
"""End-to-end JSON-RPC 2.0 tests for `say-lsp`."""
import argparse
import json
import os
import subprocess
import sys


def encode_msg(obj):
    body = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body


def read_msg(stream):
    headers = {}
    while True:
        line = stream.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        decoded = line.decode("ascii", errors="replace").strip()
        if ":" in decoded:
            k, v = decoded.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    cl = int(headers.get("content-length", "0"))
    if cl <= 0:
        return None
    body = stream.read(cl)
    if len(body) != cl:
        return None
    return json.loads(body.decode("utf-8"))


def utf16_len(s):
    return len(s.encode("utf-16-le")) // 2


def run_raw_header(bin_path, raw_bytes):
    proc = subprocess.Popen(
        [bin_path],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    out, _ = proc.communicate(input=raw_bytes, timeout=10)
    return proc.returncode, out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="./say-lsp", help="Path to say-lsp binary")
    args = ap.parse_args()
    bin_path = os.path.abspath(args.bin)

    passed = 0
    failed = 0

    def check(name, cond, detail=""):
        nonlocal passed, failed
        if cond:
            print(f"PASS  {name}")
            passed += 1
        else:
            print(f"FAIL  {name}: {detail}")
            failed += 1

    # --- Session 1: Full LSP lifecycle + features + Nepali UTF-16 ---
    proc = subprocess.Popen(
        [bin_path],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    try:
        # 1. initialize
        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}))
        proc.stdin.flush()
        resp = read_msg(proc.stdout)
        caps = (resp or {}).get("result", {}).get("capabilities", {})
        check("initialize advertises capabilities",
              caps.get("hoverProvider") is True and caps.get("definitionProvider") is True and caps.get("renameProvider") is True,
              resp)

        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "method": "initialized", "params": {}}))
        proc.stdin.flush()

        # 2. didOpen with annotation mismatch -> diagnostics
        uri = "file:///tmp/demo.say"
        bad_src = 'set count: number = "oops"\n'
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didOpen",
            "params": {"textDocument": {"uri": uri, "languageId": "say", "version": 1, "text": bad_src}},
        }))
        proc.stdin.flush()
        diag_msg = read_msg(proc.stdout)
        diags = (diag_msg or {}).get("params", {}).get("diagnostics", [])
        check("didOpen publishes mismatch diagnostic", len(diags) == 1, diag_msg)

        # 3. didChange with blueprint collision -> deduplicated to exactly 1 diagnostic
        coll_src = (
            "define blueprint T(x):\n"
            "    define task get():\n"
            "        give back x\n"
            "define task wrap(items: list of T) -> list of T:\n"
            "    give back items\n"
        )
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": uri, "version": 2},
                "contentChanges": [{"text": coll_src}],
            },
        }))
        proc.stdin.flush()
        diag_msg = read_msg(proc.stdout)
        diags = (diag_msg or {}).get("params", {}).get("diagnostics", [])
        check("blueprint collision diagnostic deduplicated to 1", len(diags) == 1, diags)

        # 4. didChange with clean code + Nepali text -> 0 diagnostics, hover/def/rename/symbols
        clean_src = (
            "define task add(a: number, b: number) -> number:\n"
            "    give back a + b\n"
            'keep greeting = "नमस्ते"\n'
            "set total: number = add(2, 3)\n"
        )
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": uri, "version": 3},
                "contentChanges": [{"text": clean_src}],
            },
        }))
        proc.stdin.flush()
        diag_msg = read_msg(proc.stdout)
        diags = (diag_msg or {}).get("params", {}).get("diagnostics", [])
        check("clean Nepali script has 0 diagnostics", len(diags) == 0, diags)

        # 5. documentSymbol
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0", "id": 2, "method": "textDocument/documentSymbol",
            "params": {"textDocument": {"uri": uri}},
        }))
        proc.stdin.flush()
        syms = (read_msg(proc.stdout) or {}).get("result", [])
        names = [s.get("name") for s in syms]
        check("documentSymbol lists add, greeting, total",
              "add" in names and "greeting" in names and "total" in names, names)

        # 6. hover on `add` call at line 3 (0-based)
        call_line = "set total: number = add(2, 3)"
        add_u16 = utf16_len(call_line[:call_line.index("add")])
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0", "id": 3, "method": "textDocument/hover",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": add_u16}},
        }))
        proc.stdin.flush()
        hover = (read_msg(proc.stdout) or {}).get("result", {})
        hover_val = ((hover or {}).get("contents") or {}).get("value", "")
        check("hover returns task add type", "add" in hover_val and "number" in hover_val, hover)

        # 7. definition on `add` call -> line 0
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0", "id": 4, "method": "textDocument/definition",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": add_u16}},
        }))
        proc.stdin.flush()
        defn = (read_msg(proc.stdout) or {}).get("result", {})
        check("definition jumps to line 0", (defn or {}).get("range", {}).get("start", {}).get("line") == 0, defn)

        # 8. completion
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0", "id": 5, "method": "textDocument/completion",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": 0}},
        }))
        proc.stdin.flush()
        comp = (read_msg(proc.stdout) or {}).get("result", [])
        labels = [c.get("label") for c in comp]
        check("completion contains keywords and symbols",
              "define task" in labels and "add" in labels and "greeting" in labels, labels[:10])

        # 9. rename `add` -> `sum_nums`
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0", "id": 6, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": uri}, "position": {"line": 3, "character": add_u16}, "newName": "sum_nums"},
        }))
        proc.stdin.flush()
        ren = (read_msg(proc.stdout) or {}).get("result", {})
        edits = (ren or {}).get("changes", {}).get(uri, [])
        check("rename updates declaration and call site", len(edits) >= 2, ren)

        # 10. Nepali UTF-16 hover after "नमस्ते" on same line
        nep_uri = "file:///tmp/nepali.say"
        nep_line = 'set res = target if yes otherwise "नमस्ते"'
        # Put "नमस्ते" BEFORE target!
        nep_src = (
            "keep target: number = 7\n"
            'set res = "नमस्ते" if no otherwise target\n'
        )
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0",
            "method": "textDocument/didOpen",
            "params": {"textDocument": {"uri": nep_uri, "languageId": "say", "version": 1, "text": nep_src}},
        }))
        proc.stdin.flush()
        _ = read_msg(proc.stdout)  # diagnostics
        line1 = 'set res = "नमस्ते" if no otherwise target'
        target_u16 = utf16_len(line1[:line1.index("target")])
        target_byte = len(line1[:line1.index("target")].encode("utf-8"))
        assert target_byte != target_u16, "sanity: Nepali byte offset must differ from UTF-16 offset"
        proc.stdin.write(encode_msg({
            "jsonrpc": "2.0", "id": 7, "method": "textDocument/hover",
            "params": {"textDocument": {"uri": nep_uri}, "position": {"line": 1, "character": target_u16}},
        }))
        proc.stdin.flush()
        nhover = (read_msg(proc.stdout) or {}).get("result", {})
        nh_val = ((nhover or {}).get("contents") or {}).get("value", "")
        check("hover after Nepali नमस्ते uses UTF-16 column",
              "target" in nh_val and "number" in nh_val, f"u16={target_u16} byte={target_byte} hover={nhover}")

        # 11. shutdown + exit -> rc 0
        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "id": 99, "method": "shutdown", "params": None}))
        proc.stdin.flush()
        sd = read_msg(proc.stdout)
        check("shutdown returns null result", (sd or {}).get("result") is None and "error" not in (sd or {}), sd)

        proc.stdin.write(encode_msg({"jsonrpc": "2.0", "method": "exit", "params": None}))
        proc.stdin.flush()
        rc = proc.wait(timeout=10)
        check("exit returns 0 after shutdown", rc == 0, f"rc={rc}")
    finally:
        if proc.poll() is None:
            proc.kill()

    # --- Session 2: Malformed / oversized Content-Length headers ---
    for label, hdr in [
        ("negative Content-Length rejected", b"Content-Length: -5\r\n\r\n"),
        ("non-numeric Content-Length rejected", b"Content-Length: abc\r\n\r\n"),
        ("zero Content-Length rejected", b"Content-Length: 0\r\n\r\n"),
        ("oversized >8MB Content-Length rejected", b"Content-Length: 9000000\r\n\r\n"),
    ]:
        rc, out = run_raw_header(bin_path, hdr)
        ok = (rc != 0) and (b"-32700" in out)
        check(label, ok, f"rc={rc} out={out!r}")

    print(f"\ntest_lsp.py: {passed}/{passed + failed} passed")
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
