"""python tools/crash_report_test.py [redline.exe]: makes the game stop on an error (a game folder with a broken game) and
checks the report its box offers to open (runtime/report.h, the launcher's too): the error, the memory line, no names or
folders of the player's however a log writes them, and an address GitHub takes. Opens no box and no browser; a window
shows for a moment, three times."""
import os, re, subprocess, sys, tempfile, urllib.parse
exe = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/redline.exe")
port = os.path.dirname(os.path.dirname(exe))
paths = [  # a folder in Windows' code page (Python's, the game's), then in UTF-8 (zig's)
    (r"'{}\\Forza.xbe'", "'<game>\\Forza.xbe'"), ("{}/media", "<game>/media")]
for user, pc, logged, hidden in (  # either name may be a part of the other
        ("ott", "OTT-PC", "the bottom row, ott's own, Ott_save on OTT-PC, scott, ottawa",
         "the bottom row, <user>'s own, <user>_save on <pc>, scott, ottawa"),
        ("Ott Lane", "OTT", "Ott Lane on OTT, scott", "<user> on <pc>, scott"),
        ("Someone Ünal", "PC", r"C:\Users\SOMEON~1\Temp, C:\\Users\\Zoë Lane\\x, 'C:\Users\O'BRIE~1\x', C:/users/Zoë: no",
         r"C:\Users\<user>\Temp, C:\\Users\\<user>\\x, 'C:\Users\<user>\x', C:/users/<user>: no")):
    # once with the game's folder inside the port's
    with tempfile.TemporaryDirectory(prefix="Zoë's ", dir=os.path.dirname(exe) if pc == "OTT" else None) as tmp:
        log, out, game = os.path.join(tmp, "log.txt"), os.path.join(tmp, "url.txt"), os.path.join(tmp, "nogame")
        env = {k: v for k, v in os.environ.items() if k != "TESTKEYS"}
        env.update(CRASHREPORT_FILE=out, USERNAME=user, COMPUTERNAME=pc)
        with open(log, "wb") as f:
            for i in range(3000):  # as if the game had logged it: more than a report holds, then what counts
                f.write(b"[hitch] %d ms (0.7 ms), 0%% of \\x\\\r\n[wheel] force +0.1\n" % i)
            for shown, _ in paths:
                for name in (game, game.replace("\\", "\\\\"), game.replace("\\", "/").upper()):
                    f.write(shown.format(name).encode("mbcs") + b"\n" + shown.format(name).encode() + b"\n")
            f.write((logged + "\n").encode("mbcs") + port.replace("\\", "/").encode() + b"/tools\n")
            f.flush()
            os.mkdir(game)
            open(os.path.join(game, "Forza.xbe"), "w").close()
            subprocess.run([exe, game], cwd=tmp, env=env, stderr=f, stdout=f, timeout=60)
        url = open(out).read()
        query = urllib.parse.parse_qs(urllib.parse.urlparse(url).query)
    title, body = query["title"][0], query["body"][0]
    print(len(url), title, "\n" + body)
    assert hidden in body, "names"
    assert title.startswith("Crash: <game>") and "is not an XBE" in title, "title"
    memory = [line for line in body.splitlines() if line.startswith("  memory in MB: the game's ")]
    assert len(memory) == 1 and "RAM 0 of" not in memory[0] and " of 0 left" not in memory[0], "memory line"
    for _, clean in paths:
        assert body.count(clean) + body.count(clean.replace("\\", "\\\\")) >= 6, clean
    assert "<port>/tools" in body, "the port's folder"
    assert not re.search("zoë|zo�|lane|" + re.escape(os.path.basename(port)), body.lower()), "a name"
    signin = len("https://github.com/login?return_to=" + urllib.parse.quote(url, safe=""))
    assert len(url) <= 4000 and signin <= 6700, f"too long: {len(url)}, {signin} at the sign-in page"
    assert len(url) > 3000 or signin > 5000, "the log's end is short"
    first = body.split("```\n")[-2 if body.endswith("```\n") else -1].splitlines()[0]
    assert re.fullmatch(r"\[hitch\] \d+ ms \(0\.7 ms\), 0% of \\x\\", first), "half a line: " + first
    assert "[wheel] force" not in body, "noise"
print("crash report: OK")
