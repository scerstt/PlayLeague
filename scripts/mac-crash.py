# Prints the newest macOS crash reports of Play League: why, and the crashed thread's calls. For the test builds.
import glob, json, os, sys, time
d = os.path.expanduser("~/Library/Logs/DiagnosticReports/")
for _ in range(20):  # macOS writes the report a few seconds after the crash
    files = sorted(glob.glob(d + "Play League*.ips"), key=os.path.getmtime)
    if files or "--wait" not in sys.argv: break
    time.sleep(2)
for f in files[-3:]:
    r = json.loads(open(f).read().split("\n", 1)[1])
    print("==", os.path.basename(f), r.get("exception"), r.get("termination", {}).get("indicator"))
    images = r["usedImages"]
    for i, t in enumerate(r["threads"]):
        if not (t.get("triggered") or "--all" in sys.argv): continue
        print("-- thread", i, t.get("name") or t.get("queue") or "", "(crashed)" if t.get("triggered") else "")
        for fr in t["frames"][:30]:
            print("  ", images[fr["imageIndex"]].get("name"), fr.get("symbol", hex(fr["imageOffset"])), "+", fr.get("symbolLocation", ""))
sys.exit(1 if files else 0)
