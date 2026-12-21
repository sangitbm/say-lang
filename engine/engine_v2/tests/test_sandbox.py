#!/usr/bin/env python3
"""Sandbox permission tests for the Say VM: scoped --allow-read / --allow-write / --allow-env,
symlink escapes and `..` traversal. Usage: python3 engine_v2/tests/test_sandbox.py --bin ./say"""
import argparse
import os
import subprocess
import sys
import tempfile


def run(binary, flags, code, cwd, env_extra=None):
    script = os.path.join(cwd, "t.say")
    with open(script, "w", encoding="utf-8") as f:
        f.write(code)
    env = dict(os.environ)
    if env_extra:
        env.update(env_extra)
    p = subprocess.run([binary] + flags + ["run", "t.say"], cwd=cwd, env=env,
                       capture_output=True, text=True, timeout=20)
    return p.returncode, p.stdout + p.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    binary = os.path.abspath(ap.parse_args().bin)
    passed = failed = 0

    def expect(name, ok, out):
        nonlocal passed, failed
        if ok:
            passed += 1
            print(f"  PASS  {name}")
        else:
            failed += 1
            print(f"  FAIL  {name}\n{out}")

    with tempfile.TemporaryDirectory(prefix="say_sbx_") as root:
        data = os.path.join(root, "data")
        secret = os.path.join(root, "secret")
        os.makedirs(data)
        os.makedirs(secret)
        with open(os.path.join(data, "ok.txt"), "w") as f:
            f.write("INSIDE_OK")
        with open(os.path.join(secret, "key.txt"), "w") as f:
            f.write("TOPSECRET")

        rc, out = run(binary, ["--safe", "--allow-read=data"], 'show read "data/ok.txt"\n', root)
        expect("read inside granted folder", rc == 0 and "INSIDE_OK" in out, out)

        rc, out = run(binary, ["--safe", "--allow-read=data"], 'show read "secret/key.txt"\n', root)
        expect("read outside granted folder is blocked", rc != 0 and "TOPSECRET" not in out and "Permission denied" in out, out)

        rc, out = run(binary, ["--safe", "--allow-read=data"], 'show read "data/../secret/key.txt"\n', root)
        expect("'..' traversal is blocked", rc != 0 and "TOPSECRET" not in out, out)

        rc, out = run(binary, ["--safe", "--allow-read=datab"], 'show read "data/ok.txt"\n', root)
        expect("prefix lookalike folder does not match", rc != 0 and "INSIDE_OK" not in out, out)

        link = os.path.join(data, "escape.txt")
        try:
            os.symlink(os.path.join(secret, "key.txt"), link)
            rc, out = run(binary, ["--safe", "--allow-read=data"], 'show read "data/escape.txt"\n', root)
            expect("symlink escaping the granted folder is blocked", rc != 0 and "TOPSECRET" not in out, out)
        except (OSError, NotImplementedError):
            print("  SKIP  symlink escape (symlinks not available)")

        rc, out = run(binary, ["--safe", "--allow-read"], 'show read "secret/key.txt"\n', root)
        expect("bare --allow-read grants all reads", rc == 0 and "TOPSECRET" in out, out)

        rc, out = run(binary, ["--safe", "--allow-write=data"], 'save "hi" to "data/new.txt"\nshow "done"\n', root)
        expect("write inside granted folder", rc == 0 and os.path.exists(os.path.join(data, "new.txt")), out)

        rc, out = run(binary, ["--safe", "--allow-write=data"], 'save "hi" to "secret/new.txt"\n', root)
        expect("write outside granted folder is blocked", rc != 0 and not os.path.exists(os.path.join(secret, "new.txt")), out)

        rc, out = run(binary, ["--safe", "--allow-env=SAY_OK_KEY"], 'show env "SAY_OK_KEY"\n', root,
                      {"SAY_OK_KEY": "visible", "SAY_HIDDEN_KEY": "hidden"})
        expect("granted env key is readable", rc == 0 and "visible" in out, out)

        rc, out = run(binary, ["--safe", "--allow-env=SAY_OK_KEY"], 'show env "SAY_HIDDEN_KEY"\n', root,
                      {"SAY_OK_KEY": "visible", "SAY_HIDDEN_KEY": "hidden"})
        expect("other env key is blocked", rc != 0 and "hidden" not in out.replace("SAY_HIDDEN_KEY", ""), out)

        rc, out = run(binary, ["--safe"], 'serve on port 8099\n', root)
        expect("network blocked without --allow-net", rc != 0 and "Permission denied" in out, out)

        rc, out = run(binary, [], 'show read "secret/key.txt"\n', root)
        expect("no --safe: normal file access", rc == 0 and "TOPSECRET" in out, out)

    print(f"Sandbox tests: {passed}/{passed + failed} passed.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
