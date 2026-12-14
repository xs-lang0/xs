#!/usr/bin/env python3
"""Checks LEARN.md against the xs it ships with.

  - it says it was reviewed for this version (VERSION)
  - every ```xs block does what it says, on every backend
  - everything the language has is in there: keywords, builtins, methods,
    every member of every module, every command
  - it hasn't grown past its size limit

What a block's first line says after `xs`:

  (nothing)     runs on the interpreter, the VM and the JIT, and prints
                what its comments say: each `println(...)  -- text` line
                prints text, in order, as does each `-- > text` line
  quiet         runs, whatever it prints
  check         only has to pass `xs check`
  fails CODE    has to be refused, or stop, mentioning CODE
  file NAME     is written to NAME for the blocks after it to use
  only BACKEND  like a plain block, on that backend alone
  not BACKEND   like a plain block, on the others
"""
import os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
XS = os.environ.get("XS") or os.path.join(ROOT, "xs.exe" if os.path.exists(os.path.join(ROOT, "xs.exe")) else "xs")
DOC = os.path.join(ROOT, "LEARN.md")
MAX_BYTES = 50000
problems = []


def read(*p):
    with open(os.path.join(ROOT, *p), encoding="utf-8") as f:
        return f.read().replace("\r\n", "\n")


def plain(s):
    return re.sub(r"\x1b\[[0-9;]*m", "", s)


doc = read("LEARN.md")
version = read("VERSION").strip()

m = re.search(r"Reviewed for xs (\d+\.\d+\.\d+)", doc)
if not m or m.group(1) != version:
    problems.append("LEARN.md was reviewed for %s and this is %s: read it top to bottom against what "
                    "changed, fix and tighten it, then change the line near its top"
                    % (m.group(1) if m else "no version", version))
size = len(doc.encode("utf-8"))
if size > MAX_BYTES:
    problems.append("LEARN.md is %d bytes, over %d: work new things into what's there and cut what "
                    "they replace instead of adding on" % (size, MAX_BYTES))

# ---- the examples

work = tempfile.mkdtemp(prefix="xs_learn_")
env = dict(os.environ, XS_GFX="headless", XS_GFX_FRAMES="3", NO_COLOR="1")


def run(args):
    try:
        p = subprocess.run([XS] + args, cwd=work, env=env, stdin=subprocess.DEVNULL, timeout=60,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    except subprocess.TimeoutExpired:
        return 124, "", "timed out"
    dec = lambda b: plain(b.decode("utf-8", "replace").replace("\r\n", "\n"))
    return p.returncode, dec(p.stdout), dec(p.stderr)


def wanted(code):
    out = []
    for line in code.split("\n"):
        m = re.match(r"\s*-- > ?(.*)$", line)
        if m:
            out.append(m.group(1).rstrip())
            continue
        m = re.match(r"\s*(?!--).*\bprintln\(.*?\)[ })]*\s+-- (.*)$", line)
        if m:
            out.append(m.group(1).rstrip())
    return out


n_blocks = 0
for m in re.finditer(r"^```xs([^\n]*)\n(.*?)^```$", doc, re.M | re.S):
    words, code = m.group(1).split(), m.group(2)
    where = "LEARN.md:%d" % (doc.count("\n", 0, m.start()) + 1)
    kind = words[0] if words else ""
    n_blocks += 1
    if kind == "file":
        path = os.path.join(work, words[1])
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(code)
        continue
    with open(os.path.join(work, "block.xs"), "w", encoding="utf-8", newline="\n") as f:
        f.write(code)
    if kind == "check":
        rc, out, err = run(["check", "block.xs"])
        if rc:
            problems.append("%s: xs check refuses it: %s" % (where, (out + err).strip()[:300]))
        continue
    backends = ["interp", "vm", "jit"]
    if kind == "only":
        backends = [words[1]]
    elif kind == "not":
        backends.remove(words[1])
    for be in backends:
        rc, out, err = run(["--" + be, "block.xs"])
        if kind == "fails":
            if rc == 0 or words[1] not in out + err:
                problems.append("%s (%s): should fail with %s, got exit %d: %s"
                                % (where, be, words[1], rc, (out + err).strip()[:300]))
            continue
        if rc:
            problems.append("%s (%s): exit %d: %s" % (where, be, rc, (err or out).strip()[:300]))
            continue
        if kind == "quiet":
            continue
        want, got = wanted(code), [l.rstrip() for l in out.split("\n") if l.strip()]
        if want != got:
            at = next((i for i, (a, b) in enumerate(zip(want, got)) if a != b), min(len(want), len(got)))
            problems.append("%s (%s): line %d of its output: the page says %r, xs prints %r"
                            % (where, be, at + 1, want[at] if at < len(want) else None,
                               got[at] if at < len(got) else None))

# ---- is everything in there?

names = set(re.findall(r"[A-Za-z_][A-Za-z0-9_]*\??", doc))


def need(kind, words):
    missing = sorted(w for w in words if w not in names)
    if missing:
        problems.append("LEARN.md says nothing of these %s: %s" % (kind, ", ".join(missing)))


need("keywords", re.findall(r'\{"([a-z_]+)",\s*TK_', read("src", "core", "lexer.c")))

vm = read("src", "vm", "vm.c")
need("builtins", [w for w in re.findall(r'REG\("([A-Za-z_]+)"', vm) if not w.startswith("__")])

mods = set(re.findall(r'\{ "([A-Za-z0-9_]+)",\s*make_\w+_module \}', read("src", "runtime", "builtins.c"))) | {"io", "os"}
with open(os.path.join(work, "mods.xs"), "w", encoding="utf-8", newline="\n") as f:
    for name in sorted(mods):
        f.write('import %s as m_%s\nprintln("%s", m_%s.keys().join(" "))\n' % ((name,) * 4))
rc, out, err = run(["mods.xs"])
if rc:
    problems.append("couldn't list the modules: " + err[:300])
for line in out.split("\n"):
    if not line.strip():
        continue
    name, *members = line.split()
    sec = re.search(r"^\| `%s` \|(.*)$" % re.escape(name), doc, re.M)
    if not sec:
        problems.append("LEARN.md has no row for the module " + name)
        continue
    have = set(re.findall(r"[A-Za-z_][A-Za-z0-9_]*", sec.group(1)))
    missing = [w for w in members if w not in have]
    if missing:
        problems.append("the row for %s leaves out: %s" % (name, ", ".join(missing)))

js = read("src", "transpiler", "js_runtime.c")
block = js[js.index("js_rt_methods[] ="):]
need("methods", re.findall(r"[a-z_]+", block[block.index('"'):block.index(";")]))

rc, out, err = run(["--help"])
cmds = re.findall(r"^  ([a-z]+)[ <\[]", out.split("Commands:")[1].split("Flags")[0], re.M)
flags = re.findall(r"(--[a-z][a-z-]*)", out.split("Flags")[1])
need("commands", cmds)
for fl in sorted(set(flags)):
    if fl not in doc:
        problems.append("LEARN.md says nothing of the flag " + fl)

shutil.rmtree(work, ignore_errors=True)
for p in problems:
    print("  FAIL  " + p)
print("[learn] %d blocks, %d bytes of %d, %d problems" % (n_blocks, size, MAX_BYTES, len(problems)))
sys.exit(1 if problems else 0)
