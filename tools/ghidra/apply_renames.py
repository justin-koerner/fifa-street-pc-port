"""Re-apply symbols/renames.tsv to a Ghidra GUI project through GhidraMCP (127.0.0.1:8080)."""
import csv, sys, urllib.parse, urllib.request

BASE = "http://127.0.0.1:8080"
path = sys.argv[1] if len(sys.argv) > 1 else "symbols/renames.tsv"
for row in csv.DictReader(open(path, encoding="utf-8"), delimiter="\t"):
    data = urllib.parse.urlencode({"function_address": row["address"], "new_name": row["name"]}).encode()
    print(row["address"], row["name"], urllib.request.urlopen(BASE + "/rename_function_by_address", data).read().decode()[:60])
