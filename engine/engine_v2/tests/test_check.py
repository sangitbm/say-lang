#!/usr/bin/env python3
"""End-to-end CLI tests for `say check [--strict] [--json]`."""
import argparse
import json
import os
import subprocess
import sys
import tempfile


def run_cmd(bin_path, args, cwd=None):
    return subprocess.run(
        [bin_path] + args,
        capture_output=True,
        text=True,
        cwd=cwd,
        timeout=15,
    )


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default="./say", help="Path to say binary")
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

    with tempfile.TemporaryDirectory() as td:
        # 1. Valid annotated script passes non-strict and strict
        ok_file = os.path.join(td, "ok.say")
        with open(ok_file, "w", encoding="utf-8") as f:
            f.write(
                "define task add(a: number, b: number) -> number:\n"
                "    give back a + b\n"
                "set res: number = add(2, 3)\n"
                "show res\n"
            )
        r = run_cmd(bin_path, ["check", ok_file])
        check("check valid (non-strict)", r.returncode == 0, r.stderr)
        r = run_cmd(bin_path, ["check", "--strict", ok_file])
        check("check valid (--strict)", r.returncode == 0, r.stderr)

        # 2. Annotation mismatch fails in both modes
        bad_ann = os.path.join(td, "bad_ann.say")
        with open(bad_ann, "w", encoding="utf-8") as f:
            f.write('set n: number = "oops"\n')
        r = run_cmd(bin_path, ["check", bad_ann])
        check("check annotation mismatch fails", r.returncode != 0, r.stdout + r.stderr)

        # 3. --json emits valid JSON array with diagnostic fields
        r = run_cmd(bin_path, ["check", "--json", bad_ann])
        try:
            data = json.loads(r.stdout)
            valid_json = isinstance(data, list) and len(data) >= 1 and "message" in data[0]
        except Exception as exc:
            valid_json = False
            data = str(exc)
        check("check --json valid diagnostics", r.returncode != 0 and valid_json, f"stdout={r.stdout!r} parsed={data}")

        # 4. Blueprint vs single-letter generic param collision error
        coll = os.path.join(td, "collision.say")
        with open(coll, "w", encoding="utf-8") as f:
            f.write(
                "define blueprint T(x):\n"
                "    define task get():\n"
                "        give back x\n"
                "define task wrap(items: list of T) -> list of T:\n"
                "    give back items\n"
            )
        r = run_cmd(bin_path, ["check", coll])
        check("check T blueprint collision fails", r.returncode != 0, r.stdout + r.stderr)

        # 5. Unannotated dynamic code passes non-strict, caught in --strict
        dyn = os.path.join(td, "dyn.say")
        with open(dyn, "w", encoding="utf-8") as f:
            f.write('set v = 10\nset v = "ten"\n')
        r_ns = run_cmd(bin_path, ["check", dyn])
        r_st = run_cmd(bin_path, ["check", "--strict", dyn])
        check("dynamic reassign ok in non-strict", r_ns.returncode == 0, r_ns.stderr)
        check("dynamic reassign fails in --strict", r_st.returncode != 0, r_st.stdout + r_st.stderr)

        # 6. Imported unannotated task signature inference via `use`
        lib = os.path.join(td, "math_lib.say")
        with open(lib, "w", encoding="utf-8") as f:
            f.write(
                "define task triple(n):\n"
                "    give back n * 3\n"
            )
        caller_ok = os.path.join(td, "caller_ok.say")
        with open(caller_ok, "w", encoding="utf-8") as f:
            f.write(
                'use "math_lib.say"\n'
                "set out: number = triple(4)\n"
                "show out\n"
            )
        r = run_cmd(bin_path, ["check", "--strict", caller_ok], cwd=td)
        check("use import inferred ok", r.returncode == 0, r.stderr)

        caller_bad = os.path.join(td, "caller_bad.say")
        with open(caller_bad, "w", encoding="utf-8") as f:
            f.write(
                'use "math_lib.say"\n'
                "set out: text = triple(4)\n"
                "show out\n"
            )
        r = run_cmd(bin_path, ["check", "--strict", caller_bad], cwd=td)
        check("use import mismatch caught", r.returncode != 0, r.stdout + r.stderr)

    print(f"\ntest_check.py: {passed}/{passed + failed} passed")
    sys.exit(0 if failed == 0 else 1)


if __name__ == "__main__":
    main()
