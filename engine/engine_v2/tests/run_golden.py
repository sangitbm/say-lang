#!/usr/bin/env python3
"""Cross-platform golden test runner for Say (.say) examples and Error Coach stderr cases."""
import argparse
import os
import re
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
V2_ROOT = os.path.dirname(SCRIPT_DIR)
ENGINE_ROOT = os.path.dirname(V2_ROOT)
EXAMPLES_DIR = os.path.join(ENGINE_ROOT, "examples")
ERR_CASES_DIR = os.path.join(SCRIPT_DIR, "error_cases")
GOLDEN_DIR = os.path.join(SCRIPT_DIR, "golden")
TMP_DIR = os.path.join(ENGINE_ROOT, "_say_tmp")

# Per-example stdin and CLI args (server_demo.say is tested separately via HTTP harness)
CASES = [
    ("hello.say",             [],               ""),
    ("v02_demo.say",          [],               ""),
    ("v03_demo.say",          [],               ""),
    ("all_21_topics.say",     [],               ""),
    ("operators_demo.say",    [],               ""),
    ("v05_ecosystem_demo.say",[],               ""),
    ("v05_full_demo.say",     ["hello", "world"], ""),
    ("v06_demo.say",          [],               ""),
    ("security_tests.say",    [],               ""),
    ("calc_1line.say",        [],               "2 + 3 * 4\n"),
    ("calc_short.say",        [],               "10\n+\n5\n"),
]

ERROR_CASES = [
    "err_undef_var.say",
    "err_div_zero.say",
    "err_const_reassign.say",
]


_ERR_HDR_RE = re.compile(r"^(Say Error Coach \()([^,]+)(, Line \d+(?:, Col \d+)?\):)$")

def _norm_err_header(line: str) -> str:
    m = _ERR_HDR_RE.match(line)
    if not m:
        return line
    path = m.group(2)
    for prefix in (ENGINE_ROOT + os.sep, ENGINE_ROOT.replace("\\", "/") + "/"):
        if path.startswith(prefix):
            path = path[len(prefix):]
    path = path.replace("\\", "/")
    return f"{m.group(1)}{path}{m.group(3)}"

def normalize_output(text: str) -> str:
    """Normalize line endings, Error Coach header paths only, and dynamic outputs."""
    text = text.replace("\r\n", "\n")
    out_lines = []
    for line in text.splitlines():
        if line.startswith("Say Error Coach ("):
            out_lines.append(_norm_err_header(line))
        elif any(k in line for k in ("Today:", "Now:", "Year:", "Time ms:", "Random:", "Token:", "pbkdf2$")):
            prefix = line.split(":", 1)[0]
            out_lines.append(f"{prefix}: <DYNAMIC>")
        else:
            out_lines.append(line)
    return "\n".join(out_lines) + ("\n" if text.endswith("\n") else "")


def run_case(binary: str, script_path: str, cli_args, stdin_data: str):
    os.makedirs(TMP_DIR, exist_ok=True)
    # Pass portable relative path from ENGINE_ROOT so Error Coach prints identical paths on all OSes
    rel_script = os.path.relpath(script_path, ENGINE_ROOT).replace("\\", "/")
    cmd = [binary, "run", rel_script] + cli_args
    proc = subprocess.run(
        cmd,
        input=stdin_data,
        capture_output=True,
        text=True,
        cwd=ENGINE_ROOT,
        timeout=15,
    )
    return proc.returncode, normalize_output(proc.stdout), normalize_output(proc.stderr)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True, help="Path to Say binary (e.g. ./say_old)")
    ap.add_argument("--record", action="store_true", help="Record golden outputs from --bin")
    args = ap.parse_args()

    binary = os.path.abspath(args.bin)
    os.makedirs(GOLDEN_DIR, exist_ok=True)
    shutil.rmtree(TMP_DIR, ignore_errors=True)
    os.makedirs(TMP_DIR, exist_ok=True)

    passed = 0
    failed = 0

    all_runs = [(os.path.join(EXAMPLES_DIR, f), f, a, s, False) for (f, a, s) in CASES]
    all_runs += [(os.path.join(ERR_CASES_DIR, f), f, [], "", True) for f in ERROR_CASES]

    try:
        for script_path, name, cli_args, stdin_data, expect_err in all_runs:
            rc, out, err = run_case(binary, script_path, cli_args, stdin_data)
            base = os.path.join(GOLDEN_DIR, name)
            if args.record:
                with open(base + ".out", "w", encoding="utf-8", newline="\n") as f:
                    f.write(out)
                with open(base + ".err", "w", encoding="utf-8", newline="\n") as f:
                    f.write(err)
                with open(base + ".rc", "w", encoding="utf-8", newline="\n") as f:
                    f.write(f"{rc}\n")
                status = "RECORDED"
                if expect_err and rc == 0:
                    status = "WARN(rc=0)"
                print(f"  {status:10s} {name:26s} (rc={rc})")
                passed += 1
            else:
                exp_out = open(base + ".out", encoding="utf-8").read()
                exp_err = open(base + ".err", encoding="utf-8").read()
                exp_rc = int(open(base + ".rc", encoding="utf-8").read().strip())
                if rc == exp_rc and out == exp_out and err == exp_err:
                    print(f"  PASS       {name:26s} (rc={rc})")
                    passed += 1
                else:
                    print(f"  FAIL       {name:26s} (rc={rc}, expected {exp_rc})")
                    if out != exp_out:
                        print(f"    stdout mismatch:\n      got: {out[:200]!r}\n      exp: {exp_out[:200]!r}")
                    if err != exp_err:
                        print(f"    stderr mismatch:\n      got: {err[:200]!r}\n      exp: {exp_err[:200]!r}")
                    failed += 1
    finally:
        shutil.rmtree(TMP_DIR, ignore_errors=True)

    print(f"\nGolden tests: {passed}/{passed + failed} passed.")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
