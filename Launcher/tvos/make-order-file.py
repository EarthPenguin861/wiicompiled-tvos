"""Linker order file from sampling profiles: functions that ran on the game's busy threads, hottest
first (leaf samples), then functions seen only on call stacks (their bodies run between calls).
usage: make-order-file.py MACHO OUT PROFILE_BASE... (prints coverage statistics)

MACHO must be the exact executable that recorded every profile: the profile stores no build ID, so
samples from another build resolve to the wrong functions without any error."""
import collections, importlib.util, os, struct, sys, bisect
here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("ap", os.path.join(here, "analyze-profile.py"))
ap = importlib.util.module_from_spec(spec); spec.loader.exec_module(ap)
macho, out, *bases = sys.argv[1:]
if not bases:
    sys.exit(__doc__)


def text_section(path):
    """Address range of __TEXT,__text: only real code is ordered (no stubs or other sections)."""
    data = open(path, "rb").read()
    ncmds = struct.unpack_from("<I", data, 16)[0]
    off = 32
    for _ in range(ncmds):
        cmd, cmdsize = struct.unpack_from("<II", data, off)
        if cmd == 0x19:
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            for i in range(nsects):
                s = off + 72 + i * 80
                if data[s:s + 16].rstrip(b"\0") == b"__text" and data[s + 16:s + 32].rstrip(b"\0") == b"__TEXT":
                    addr, size = struct.unpack_from("<QQ", data, s + 32)
                    return addr, addr + size
        off += cmdsize
    sys.exit("no __TEXT,__text section in " + path)


text_lo, text_hi = text_section(macho)
THREADS = ("Main thread", "GX worker", "Aurora render worker", "AX mix worker")
leaf = {t: collections.Counter() for t in THREADS}; incl = collections.Counter()
syms = None
for base in bases:
    header, threads, images = ap.load_summary(base + ".txt")
    sym = ap.Symbolizer(macho, images)
    text_vmaddr, addrs, syms = sym.text_vmaddr, sym.addrs, sym.syms
    slot_thread = {s: t["name"] for s, t in threads.items() if t["name"] in THREADS}
    for _, s, frames in ap.read_samples(base + ".bin"):
        if s not in slot_thread:
            continue
        seen = set()
        for k, pc in enumerate(frames):
            if k > 0:
                pc -= 4  # a saved return address points past its call: look up the call itself
            rel = pc - sym.main_header
            if not (0 <= rel < sym.text_vmsize):
                continue
            vm = text_vmaddr + rel
            if not (text_lo <= vm < text_hi):
                continue
            i = bisect.bisect_right(addrs, vm) - 1
            if i < 0 or not (text_lo <= addrs[i] < text_hi):
                continue
            name = syms[i][1]  # raw Mach-O name, leading underscore included
            if k == 0:
                leaf[slot_thread[s]][name] += 1
            if name not in seen:
                incl[name] += 1; seen.add(name)
count = collections.Counter(n for _, n in syms)
size = {}
for i, (a, n) in enumerate(syms):
    nxt = syms[i + 1][0] if i + 1 < len(syms) else a
    size[n] = max(size.get(n, 0), nxt - a)
def usable(n):  # unique, named, not an outlined cold fragment
    return count[n] == 1 and not n.startswith("?") and ".cold." not in n and "OUTLINED_FUNCTION" not in n
order, placed = [], set()
def add(names):
    for n in names:
        if n not in placed and usable(n):
            order.append(n); placed.add(n)
add(n for n, _ in leaf["Main thread"].most_common())          # the game thread first: it sets the frame time
for t in THREADS[1:]:
    add(n for n, _ in leaf[t].most_common())
add(n for n, _ in incl.most_common())                          # on call stacks only: bodies run between calls
main = leaf["Main thread"]; T = sum(main.values())
if T == 0 or not order:
    sys.exit("no game-thread samples resolve in " + macho + ": wrong executable or profile?")
with open(out, "w") as f:  # names only: one per line, nothing else for the linker to parse
    for n in order:
        f.write(n + "\n")
dropped = sum(v for n, v in main.items() if not usable(n))
print(f"{len(order)} functions in the order file. Below, 'samples' means game-thread leaf samples in the app's "
      f"own code (__TEXT,__text); {100*dropped/T:.1f}% of them are on names left out")
acc = b = 0
for n, v in main.most_common():
    if not usable(n): continue
    acc += v; b += size.get(n, 0)
    if acc >= 0.9 * T:
        print(f"game thread: 90% of the samples in {b/1e6:.2f} MB = {b/16384:.0f} 16K pages when packed"); break
else:
    print(f"game thread: the ordered functions hold {100*acc/T:.1f}% of the samples, {b/1e6:.2f} MB")
