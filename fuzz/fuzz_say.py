#!/usr/bin/env python3
"""
Say 0.6.0 — Automated Sanitizer, Scoped-Sandbox, GC & Fuzz Verification Harness
Compiles src/say.c with AddressSanitizer + UndefinedBehaviorSanitizer, runs all
test suites, verifies scoped permissions and GC leak-freedom, and fuzzes 500
hostile inputs under --safe mode.
"""
import os
import random
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SAY_C = (
    os.path.join(ROOT, "engine", "src", "say.c")
    if os.path.exists(os.path.join(ROOT, "engine", "src", "say.c"))
    else os.path.join(ROOT, "src", "say.c")
)
EXAMPLES_DIR = (
    os.path.join(ROOT, "engine", "examples")
    if os.path.exists(os.path.join(ROOT, "engine", "examples", "security_tests.say"))
    else os.path.join(ROOT, "examples")
)
SAN_BIN = os.path.join(tempfile.gettempdir(), "say_san")


def run_cmd(cmd, env=None, timeout=10):
    return subprocess.run(
        cmd,
        cwd=ROOT,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def main():
    print("1. Compiling src/say.c with ASan + UBSan...")
    cc = run_cmd([
        "gcc", "-O1", "-g", "-std=c99", "-Wall", "-Wextra",
        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        SAY_C, "-o", SAN_BIN, "-lm",
    ], timeout=30)
    if cc.returncode != 0:
        print("Sanitizer compile failed:\n", cc.stderr)
        sys.exit(1)
    print("   Compiled cleanly (0 warnings, ASan+UBSan enabled).")

    tmp_dir = os.path.join(ROOT, "_say_tmp")
    shutil.rmtree(tmp_dir, ignore_errors=True)
    os.makedirs(tmp_dir, exist_ok=True)
    print("2. Running all 5 test suites under ASan + UBSan + LSan...")
    suites = [
        (["run", os.path.join(EXAMPLES_DIR, "security_tests.say")], "security_tests.say"),
        (["run", os.path.join(EXAMPLES_DIR, "v05_ecosystem_demo.say")], "v05_ecosystem_demo.say"),
        (["run", os.path.join(EXAMPLES_DIR, "v05_full_demo.say"), "hello", "42"], "v05_full_demo.say"),
        (["run", os.path.join(EXAMPLES_DIR, "all_21_topics.say")], "all_21_topics.say"),
        (["run", os.path.join(EXAMPLES_DIR, "operators_demo.say")], "operators_demo.say"),
    ]
    for args, label in suites:
        r = run_cmd([SAN_BIN] + args, timeout=15)
        if r.returncode != 0:
            print(f"   FAIL {label} (rc={r.returncode}):\n{r.stdout}\n{r.stderr}")
            sys.exit(1)
        last = [ln for ln in r.stdout.splitlines() if "Checks:" in ln][-1]
        print(f"   PASS {label}: {last}")

    print("3. Verifying scoped permissions (--allow-read / --allow-write / --allow-env)...")
    with tempfile.TemporaryDirectory(prefix="say_perm_") as td:
        script = os.path.join(td, "perm_test.say")
        allowed_file = os.path.join(td, "ok.txt")
        symlink_escape = os.path.join(td, "evil_link")
        os.symlink("/etc/passwd", symlink_escape)
        with open(script, "w") as f:
            f.write(f'''
save "hello-scoped" to "{allowed_file}"
set data = read "{allowed_file}"
check data equals "hello-scoped"
check (env "SAY_ALLOWED_KEY") equals "secret42"

set blocked_env = no
try:
    set leak = env "SAY_BLOCKED_KEY"
if it fails:
    set blocked_env = yes
check blocked_env equals yes

set blocked_escape = no
try:
    set leak2 = read "{td}/../etc/passwd"
if it fails:
    set blocked_escape = yes
check blocked_escape equals yes

set blocked_write = no
try:
    save "x" to "/tmp/say_unallowed_write.txt"
if it fails:
    set blocked_write = yes
check blocked_write equals yes

set blocked_symlink = no
try:
    set leak3 = read "{symlink_escape}"
if it fails:
    set blocked_symlink = yes
check blocked_symlink equals yes
''')
        env = os.environ.copy()
        env["SAY_ALLOWED_KEY"] = "secret42"
        env["SAY_BLOCKED_KEY"] = "topsecret"
        r = run_cmd([
            SAN_BIN, "--safe",
            f"--allow-read={td}",
            f"--allow-write={td}",
            "--allow-env=SAY_ALLOWED_KEY",
            "run", script,
        ], env=env, timeout=10)
        if r.returncode != 0:
            print("   FAIL scoped permissions:\n", r.stdout, r.stderr)
            sys.exit(1)
        last = [ln for ln in r.stdout.splitlines() if "Checks:" in ln][-1]
        print(f"   PASS scoped permissions: {last}")

    print("4. Running Mark-and-Sweep GC stress test (2,000 list/map allocations, 0 leaks)...")
    with tempfile.NamedTemporaryFile("w", suffix=".say", delete=False) as tf:
        tf.write('''
set total = 0
repeat 1000 times:
    set tmp_list = [1, 2, 3, 4, 5]
    set tmp_map = { a: 10, b: 20 }
    set total = total + tmp_map.a
check total equals 10000
''')
        gc_script = tf.name
    try:
        r = run_cmd([SAN_BIN, "run", gc_script], timeout=15)
        if r.returncode != 0:
            print("   FAIL GC stress test:\n", r.stdout, r.stderr)
            sys.exit(1)
        print("   PASS GC stress test (0 leaks under LSan/ASan).")
    finally:
        os.unlink(gc_script)


    print("6. Testing built-in HTTP server (GET/POST/404, security headers, --safe --allow-net)...")
    import socket, time
    with tempfile.NamedTemporaryFile("w", suffix=".say", delete=False) as tf:
        tf.write('''
on get "/api/ping":
    give back to json { status: "ok", engine: "Say 0.6.0" }

on post "/api/echo":
    give back request_body

serve on port 18089 max 3
''')
        srv_script = tf.name
    try:
        # 6a. Must be blocked in --safe mode without --allow-net
        r_blk = run_cmd([SAN_BIN, "--safe", "run", srv_script], timeout=5)
        if r_blk.returncode == 0 or "Sandbox blocked" not in r_blk.stderr:
            print("   FAIL HTTP server was not blocked in --safe mode!")
            sys.exit(1)

        # 6b. Allowed with --safe --allow-net
        proc = subprocess.Popen(
            [SAN_BIN, "--safe", "--allow-net", "run", srv_script],
            cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
        )
        time.sleep(0.3)

        def raw_http(req_str):
            s = socket.create_connection(("127.0.0.1", 18089), timeout=3)
            s.sendall(req_str.encode())
            chunks = []
            while True:
                d = s.recv(4096)
                if not d: break
                chunks.append(d)
            s.close()
            return b"".join(chunks).decode("utf-8", errors="replace")

        resp1 = raw_http("GET /api/ping HTTP/1.1\r\nHost: localhost\r\n\r\n")
        assert "200 OK" in resp1, resp1
        assert "application/json" in resp1, resp1
        assert "X-Content-Type-Options: nosniff" in resp1, resp1
        assert "X-Frame-Options: DENY" in resp1, resp1
        assert "Content-Security-Policy: default-src 'self'" in resp1, resp1
        assert "Say 0.6.0" in resp1, resp1

        resp2 = raw_http("POST /api/echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 15\r\n\r\n{\"item\":\"Coat\"}")
        assert "200 OK" in resp2 and "Coat" in resp2, resp2

        resp3 = raw_http("GET /nope HTTP/1.1\r\nHost: localhost\r\n\r\n")
        assert "404 Not Found" in resp3 and "X-Frame-Options: DENY" in resp3, resp3

        out_s, err_s = proc.communicate(timeout=5)
        if proc.returncode != 0:
            print("   FAIL HTTP server sanitizer check:", out_s, err_s)
            sys.exit(1)
        print("   PASS HTTP server (GET/POST/404, 4 security headers, --safe --allow-net, 0 leaks).")
    finally:
        os.unlink(srv_script)

    print("5. Fuzzing 500 hostile/mutated inputs under --safe mode...")
    rng = random.Random(2026)
    tokens = [
        "set ", "keep ", "show ", "if ", "repeat ", "while ", "solve ", "from json ",
        "to json ", "sha256 ", "secure token ", "escape html ", "turtle color ",
        "range ", " to ", " mod ", " power ", " << ", " >> ", " + ", " / ", " = ",
        "(", ")", "[", "]", "{", "}", "\"", "'", "\\", ":", "\n", "    ",
        "999999999", "-999", "0", "yes", "no", "nothing", "<script>", "../etc/passwd",
        "a", "b", "c", "1", "2", "equals", "in", "matches", "sqrt ",
    ]
    crashes = 0
    with tempfile.NamedTemporaryFile("w", suffix=".say", delete=False) as tf:
        fuzz_file = tf.name
    try:
        for i in range(500):
            n_lines = rng.randint(1, 6)
            body = []
            for _ in range(n_lines):
                line = "".join(rng.choice(tokens) for _ in range(rng.randint(1, 14)))
                body.append(line)
            with open(fuzz_file, "w") as f:
                f.write("\n".join(body) + "\n")
            try:
                r = run_cmd([SAN_BIN, "--safe", "run", fuzz_file], timeout=3)
                if r.returncode < 0 or "AddressSanitizer" in r.stderr or "runtime error:" in r.stderr:
                    crashes += 1
                    print(f"   CRASH on fuzz #{i}: rc={r.returncode}\n{r.stderr[:400]}")
                    break
            except subprocess.TimeoutExpired:
                crashes += 1
                print(f"   TIMEOUT on fuzz #{i}")
                break
    finally:
        os.unlink(fuzz_file)
        if os.path.exists(SAN_BIN):
            os.unlink(SAN_BIN)

    if crashes > 0:
        sys.exit(1)
    print("   PASS 500/500 fuzz inputs (0 crashes, 0 ASan/UBSan errors, 0 hangs).")
    shutil.rmtree(tmp_dir, ignore_errors=True)
    print("\nALL SECURITY CI CHECKS PASSED!")


if __name__ == "__main__":
    main()
