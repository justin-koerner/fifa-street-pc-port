"""Re-apply symbols/renames.tsv (functions) and symbols/data_labels.tsv (data) to a Ghidra GUI project through GhidraMCP (127.0.0.1:8080)."""
import csv, sys, urllib.error, urllib.parse, urllib.request

BASE = "http://127.0.0.1:8080"
ROOT = sys.argv[1] if len(sys.argv) > 1 else "symbols"
for file, endpoint, key in (("renames.tsv", "rename_function_by_address", "function_address"),
                            ("data_labels.tsv", "rename_data", "address")):
    for row in csv.DictReader(open(f"{ROOT}/{file}", encoding="utf-8"), delimiter="\t"):
        data = urllib.parse.urlencode({key: row["address"], "new_name": row["name"]}).encode()
        try:
            print(row["address"], row["name"], urllib.request.urlopen(f"{BASE}/{endpoint}", data).read().decode()[:60])
        except urllib.error.HTTPError as e:  # e.g. no function at the address yet; reported, not fatal
            print("FAILED", row["address"], row["name"], e.code)
