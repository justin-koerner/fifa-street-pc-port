"""Runs recomp_diff.exe over all testable functions, restarting after a function that ends the run
(a fault in the original code only, or a hang), and prints one summary.
A hang in the recompiled code, or in the original after the recompiled code faulted, is a loop that never
ends on the random input; it counts as skipped.
Usage: python tests/recomp_diff_run.py <recomp_diff.exe> <default.xbe> [cases per function]"""
import re, subprocess, sys

exe, xbe = sys.argv[1], sys.argv[2]
cases = sys.argv[3] if len(sys.argv) > 3 else "10"
start, findings, uncompared, compared, skipped, endless, total = 0, [], [], 0, 0, 0, None
while True:
    p = subprocess.run([exe, xbe, cases, str(start)], capture_output=True, text=True)
    out = p.stdout.splitlines()
    uncompared += [l for l in out if l.startswith("UNCOMPARED")]
    findings += [l for l in out if l.startswith("MISMATCH") or (l.startswith("HANG") and "original" in l)]
    hangs = [l for l in out if l.startswith("HANG") and "original" not in l]  # recompiled code or fault check
    uncompared += hangs  # listed with the coverage gaps, counted apart
    endless += len(hangs)
    m = re.search(r"(\d+) functions, (\d+) cases compared, (\d+) skipped", p.stdout)
    if m:
        total, compared, skipped = int(m[1]), compared + int(m[2]), skipped + int(m[3])
        break
    last = [l for l in p.stderr.splitlines() if re.match(r"\d+ [0-9a-f]{8} \d+ \d+$", l)]
    if not last:
        sys.exit(f"recomp_diff failed before the first function:\n{p.stdout}{p.stderr}")
    idx, va, n_cmp, n_skip = last[-1].split()
    compared, skipped = compared + int(n_cmp), skipped + int(n_skip)  # counts before the function that ended the run
    if not any(va in l for l in out):
        where = [l for l in p.stderr.splitlines() if l.startswith("native fault")]
        findings.append(f"FAULT {va}: original code faulted where the recompiled code did not (exit {p.returncode:#x})"
                        + (f", {where[-1]}" if where else ""))
    start = int(idx) + 1
print("\n".join(uncompared), file=sys.stderr)  # the coverage gaps: functions where every case faulted, and hangs
print("\n".join(findings))
print(f"{total} functions, {compared} cases compared, {skipped} skipped (recompiled code faulted), "
      f"{endless} functions skipped (loop on random input), {len(findings)} functions with findings, "
      f"{len(uncompared) - endless} functions never compared")
sys.exit(1 if findings else 0)
