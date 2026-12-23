#!/usr/bin/env python3
"""drives the real tbit in a pretend terminal, with a throwaway home folder and a fake date, so your own habits are never touched."""
import datetime, fcntl, os, pty, random, re, select, signal, struct, subprocess, sys, tempfile, termios, time

BIN = os.path.abspath(os.path.join(os.path.dirname(__file__), "tbit"))
UP, DOWN, RIGHT, LEFT = "\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"
fails = 0

def check(ok, what):
    global fails
    print(("  ok    " if ok else "  FAIL  ") + what)
    fails += not ok

def plain(s): return re.sub(r"\x1b\[[0-9;?]*[a-zA-Z]", "", s)

class Term:
    def __init__(self, home, now="2026-12-17", cols=110, rows=40):
        env = dict(os.environ, HOME=home, TBIT_NOW=now, TERM="xterm-256color")
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
            os.execve(BIN, ["tbit"], env)
        self.screen = self.all = ""
        for _ in range(200):  # wait for it to start, then any key skips the intro
            self.read(.05)
            if "\x1b[?1049h" in self.all: break
        self.keys("."); self.read(.1)
    def read(self, wait=.06):
        got, end = b"", time.time() + wait
        while True:
            r, _, _ = select.select([self.fd], [], [], max(0, end - time.time()))
            if not r: break
            try: chunk = os.read(self.fd, 1 << 16)
            except OSError: break
            if not chunk: break
            got += chunk
        s = got.decode("utf-8", "replace")
        self.all += s
        if s: self.screen = s[s.rfind("\x1b[H"):] if "\x1b[H" in s else s
        return s
    def keys(self, *ks):
        for k in ks: os.write(self.fd, k.encode()); self.read()
        return plain(self.screen)
    def rows(self): return plain(self.screen).split("\n")
    def click(self, x, y, b=0): return self.keys(f"\x1b[<{b};{x};{y}M", f"\x1b[<{b};{x};{y}m")
    def size(self, cols, rows):
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0)); os.kill(self.pid, signal.SIGWINCH); self.read(.15)
        return plain(self.screen)
    def wait(self):
        for _ in range(60):
            self.read(.03)
            pid, st = os.waitpid(self.pid, os.WNOHANG)
            if pid: return st
        os.kill(self.pid, 9); os.waitpid(self.pid, 0)
        return -1
    def quit(self): os.write(self.fd, b"q"); return self.wait()

def habits(home): return os.path.join(home, ".tbit", "habits")
def data(home): return {l.split("\t")[0]: l.rstrip("\n").split("\t")[1].split() for l in open(habits(home))}
def names(home): return [l.split("\t")[0] for l in open(habits(home))]
def home(*lines):
    h = tempfile.mkdtemp(); os.makedirs(h + "/.tbit")
    if lines: open(habits(h), "w").write("".join(l + "\n" for l in lines))
    return h
def ago(n, start="2026-12-17"): return (datetime.date.fromisoformat(start) - datetime.timedelta(n)).strftime("%Y%m%d")
def wide(ch): return 2 if ord(ch) >= 0x1F300 or 0x2E80 <= ord(ch) < 0xA4D0 else 1

print("using it like a person would")
h = tempfile.mkdtemp(); t = Term(h)
check("press a" in t.keys("."), "says what to do when it's empty")
for n in ["drink water", "read 10 pages", "gym", "Fajr", "journal"]: s = t.keys("a", n, "\r")
check("fajr" in s and "Fajr" not in s and len(data(h)) == 5, "adds habits, all lowercase")
check("today, thu 17 dec" in s and "0/5 done" in s, "says what day it is and how you're doing")
t.keys(UP * 9, " ", LEFT, " ", LEFT, " ")
check(data(h)["drink water"] == ["20261215", "20261216", "20261217"], "space marks today, arrows fill in days you missed")
s = t.keys("t"); check("today" in s and re.search(r"drink water.* 3d +3d +100%", s) is not None, "t goes back to today, and the streak, best and rate are right")
t.keys(" "); check(data(h)["drink water"] == ["20261215", "20261216"], "space again undoes it")
s = t.keys("."); check(re.search(r"drink water.* 2d +2d +100%", s) is not None, "not having done today yet doesn't break a streak or drop the rate")
s = t.keys("u"); check("20261217" in data(h)["drink water"] and "undone" in s, "u undoes")
t.keys("u"); check("20261217" not in data(h)["drink water"], "u again puts it back")
s = t.keys("n"); check("remind" not in s and "remind" not in t.keys("?"), "no reminders anywhere"); t.keys(".")
for i in range(5): s = t.keys(" ", DOWN)
check("everything for today" in t.all and "5/5 done" in s, "says so when the day is done")
t.keys(UP * 9, "J"); check(names(h)[:2] == ["read 10 pages", "drink water"], "J moves a habit down")
t.keys("K"); check(names(h)[:2] == ["drink water", "read 10 pages"], "K moves it back up")
t.keys("\x1b[1;2B"); check(names(h)[1] == "drink water", "shift and an arrow does the same"); t.keys("\x1b[1;2A")

print("views and mouse")
for k, v in [("1", "1 7d"), ("2", "2 30d"), ("3", "3 90d"), ("4", "4 1y"), ("5", "5 all")]:
    t.keys(k); check("\x1b[7m " + v in t.screen, v[2:])
check("1 cell = " in t.keys("4"), "a year fits, with several days to a cell")
check("custom:21d" in t.keys("6", "\x7f" * 3, "21", "\r"), "custom takes any number of days")
check("needs to be a number" in t.keys("6", "\x7f" * 3, "abc", "\r"), "and says so if it isn't one")
t.click(3, 2); check("\x1b[7m 1 7d" in t.screen, "clicking a tab changes the view")
y = next(i for i, r in enumerate(t.rows()) if "read 10 pages" in r); row = t.rows()[y]; dots = [i for i, c in enumerate(row) if c in "·●"]
check("m t w t f s s" in t.rows()[2] and len(dots) == 4, "7d is this week, monday to sunday, with nothing for days still to come")
before = data(h)["read 10 pages"]; t.click(dots[-1] + 3, y + 1); check(data(h)["read 10 pages"] == before, "a day that hasn't happened can't be marked")
t.click(dots[0] + 1, y + 1); check("20261214" in data(h)["read 10 pages"], "clicking a dot marks that day")
t.click(dots[0] + 2, y + 1); check("20261214" not in data(h)["read 10 pages"], "the gap next to a dot counts as the dot")
t.keys("4"); x = data(h); y4 = next(i for i, r in enumerate(t.rows()) if "gym" in r); s = t.click(40, y4 + 1); check(data(h) == x and "ago" in s, "in long views a click goes to that stretch, and marks nothing")
t.keys("2", "t"); t.click(1, y + 1, 65); t.click(1, y + 1, 64); check("tbit" in t.keys("."), "the scroll wheel works")

print("changing your mind")
t.keys(UP * 9, DOWN, "r", "\x15", "read 20 pages", "\r"); check("read 20 pages" in names(h) and "read 10 pages" not in names(h), "rename")
t.keys("r", "\x15", "nope", "\x1b"); check("read 20 pages" in names(h), "esc backs out")
t.keys("d", "n"); check("read 20 pages" in names(h), "delete asks first")
x = data(h); s = t.keys("d", "y"); check("read 20 pages" not in names(h) and "u brings it back" in s, "y deletes it")
t.keys("u"); check(data(h) == x and names(h)[1] == "read 20 pages", "and u brings it back, history and all")
check("nothing was wiped" in t.keys("x", "nope", "\r") and data(h) == x, "reset needs the word reset")
s = t.keys("x", "reset", "\r"); check(names(h) == [] and os.path.exists(habits(h) + ".bak"), "reset wipes it, and keeps a backup")
t.keys("u"); check(data(h) == x, "even a reset can be undone")
t.keys("1"); check(t.quit() == 0, "q quits")
check(sorted(os.listdir(h + "/.tbit")) == ["habits", "habits.bak", "view"] and os.listdir(h) == [".tbit"], "everything it keeps is in ~/.tbit")
check("\x1b[?1049l" in t.all and "\x1b[?1000l" in t.all and "\x1b[?25h" in t.all and "\x1b[?7h" in t.all, "it leaves the terminal how it found it")
t = Term(h); check("\x1b[7m 1 7d" in t.screen, "it opens on the view you left it on"); os.kill(t.pid, signal.SIGTERM); t.wait(); check("\x1b[?1049l" in t.all, "even if it gets killed")

print("odd ones")
h = home("water\t20261216 20261217\ton=1 at=09:00 every=60 snz=0", "read\t\ton=0"); t = Term(h); t.keys(DOWN, " ")
check(data(h) == {"water": ["20261216", "20261217"], "read": ["20261217"]} and "on=" not in open(habits(h)).read(), "files from the version with reminders keep their history, and lose the reminders"); t.quit()
h = home("💧 water\t", "読書\t", "a habit with a really very long name indeed\t", "gym\t"); t = Term(h); r = [x for x in t.rows() if re.search("water|読|really|gym", x)]
ends = {sum(map(wide, x[:x.index("0d")])) for x in r}; check(len(r) == 4 and len(ends) == 1, f"emoji, japanese and long names all line up {ends}"); t.quit()
h = home("new\t20261215 20261216 20261217", "old\t" + " ".join(ago(i) for i in range(29, -1, -2))); t = Term(h); s = t.keys("3")
check(re.search(r"new.* 3d +3d +100%", s) is not None, "the rate counts from the day you started, not before"); t.quit()
h = home("a\t20261217", "b\t"); t, o = Term(h), Term(h); o.keys("j", " "); t.keys(" "); check(data(h) == {"a": [], "b": ["20261217"]}, "two open at once don't undo each other"); 
t.keys("a", "typed slowly"); o.keys("a", "from the other one", "\r"); t.keys("\r"); check(len(names(h)) == 4, "even halfway through typing"); t.quit(); o.quit()
h = home("a\t20261217"); os.chmod(habits(h), 0); pid, fd = pty.fork()
if pid == 0: os.execve(BIN, ["tbit"], dict(os.environ, HOME=h))
said = os.read(fd, 999).decode(); code = os.waitpid(pid, 0)[1] >> 8; os.chmod(habits(h), 0o644); check(code == 1 and "couldnt read" in said and data(h) == {"a": ["20261217"]}, "a file it can't read is left alone, and it says why")
h = home("a\t"); os.rename(habits(h), h + "/synced"); os.symlink(h + "/synced", habits(h)); t = Term(h); t.keys(" "); t.quit(); check(os.path.islink(habits(h)) and "20261217" in open(h + "/synced").read(), "a linked file stays linked")
h = home("a\t"); t = Term(h); os.write(t.fd, b"\x1b"); time.sleep(.005); os.write(t.fd, b"[D"); t.read(); check("(1d ago)" in plain(t.screen), "keys that arrive in pieces still work"); t.quit()
h = home(*[f"habit {i}\t{ago(i % 9)}" for i in range(60)]); t = Term(h, cols=80, rows=24); s = t.keys("."); check("1-17 of 60" in s and s.count("\n") < 24, "says when there's more than fits"); s = t.keys(DOWN * 40); check("habit 40" in s, "and scrolls to it")
for c, r in [(40, 12), (24, 8), (12, 5), (200, 60), (80, 24)]: s = t.size(c, r); check("tbit" in s and s.count("\n") < r, f"fits {c}x{r}")
t.quit()

print("weight")
random.seed(1); h = home(*[f"habit {i}\t" + " ".join(sorted(ago(d) for d in random.sample(range(1000), 600))) for i in range(200)])
print(f"  200 habits, 600 days each: {os.path.getsize(habits(h)) // 1024} kb on disk")
t0 = time.time(); t = Term(h, cols=160, rows=60); os.write(t.fd, b"12345" * 20); n = 0; t0 = time.time()
while n < 100: t.read(.02); n = t.all.count("strk"); assert time.time() - t0 < 20
ms = (time.time() - t0) * 10; print(f"  one redraw: {ms:.2f} ms"); check(ms < 5, "redraws are instant")
def used(): return float(re.sub(r".*:", "", subprocess.check_output(["ps", "-o", "time=", "-p", str(t.pid)], text=True).strip()))
a = used(); time.sleep(3); rss = int(subprocess.check_output(["ps", "-o", "rss=", "-p", str(t.pid)], text=True)); print(f"  sitting open: {used() - a:.2f} s of cpu in 3 s, {rss // 1024} mb of memory"); check(used() - a < .02 and rss < 12000, "it does nothing while you're not using it"); t.quit()
print("\n" + ("all passed" if not fails else f"{fails} failed")); sys.exit(bool(fails))
