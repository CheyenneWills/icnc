#!/usr/bin/env python3
"""
Benchmark icnc (stackless, LLVM) against icon (Arizona Icon 9.5's
interpreter, $ICON_HOME), iconx (the Unicon interpreter), iconc (the
Unicon optimizing compiler, Icon -> C) and gcon (an independent
Icon 9.5 implementation: a translator and a VM in Go and C; $GCON, or a
checkout beside icnc's built with its own build.sh).

The programs are the benchmark suite shipped with Unicon (tests/bench): the
classic Icon benchmarks plus sequential versions of the Computer Language
Benchmarks Game programs, run with the arguments Unicon's own runner uses.
ipxref is the Arizona Icon version (reads standard input).

For every benchmark and implementation the output is checked against the
interpreter's, then the program is run --runs times; the median wall time
and the peak RSS are reported.

Every run is a separate process group; on a timeout the whole group is
killed, so nothing is left running.

gcon implements Icon 9.5, not Unicon: where its output differs from the
Unicon interpreter's it is still timed, and marked; so does Arizona Icon,
which runs only the programs in Icon syntax.  jcon (Icon on the Java
virtual machine; $JCON or ../jcon) likewise, and runs only the programs in
Icon syntax.

usage: [ICNC_BASE=tree] bench/run.py [--runs N] [--only name,...] [--impls a,b,...] [--timeout s]
"""
import argparse
import os
import shutil
import signal
import statistics
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
# the benchmark programs come with the Unicon and Icon source trees
# (UNICON_HOME, ICON_HOME; see config.mk.example); their tools are put first
# on PATH
def _home(var):
    h = os.environ.get(var)
    if not h and os.path.exists(os.path.join(ROOT, "config.mk")):
        for line in open(os.path.join(ROOT, "config.mk")):
            k, _, v = line.partition("=")
            if k.strip() == var:
                h = v.strip()
    return h
UNICON_HOME, ICON_HOME = _home("UNICON_HOME"), _home("ICON_HOME")
if not UNICON_HOME or not ICON_HOME:
    sys.exit("set UNICON_HOME and ICON_HOME (source trees) in config.mk or the environment")
SRC = os.path.join(UNICON_HOME, "tests", "bench")
AZBENCH = os.path.join(ICON_HOME, "tests", "bench")
os.environ["PATH"] = os.path.join(UNICON_HOME, "bin") + os.pathsep + os.environ["PATH"]
WORK = os.path.join(HERE, "work")
ICNC = os.path.join(ROOT, "bin", "icnc")
ICONC_WRAP = os.path.join(HERE, "iconc-wrap")
# gcon: $GCON, else a built checkout beside icnc's (../gcon) or inside it
GCON = os.environ.get("GCON") or next(
    (p for p in (os.path.join(ROOT, "..", "gcon", "bin", "gcon"),
                 os.path.join(ROOT, "gcon-repo", "bin", "gcon")) if os.path.exists(p)),
    os.path.join(ROOT, "..", "gcon", "bin", "gcon"))

# name, run procedure (None: the program has its own main), arguments,
# Unicon syntax?, stdin file, check output?
# rsg and deal print random results (Unicon seeds &random randomly at
# startup), so their output is not compared.
BENCHMARKS = [
    ("concord", "run_concord", ["concord.data"], False, None, True),
    ("deal", "run_deal", ["50000"], True, None, False),
    ("ipxref", None, [], False, "ipxref.big", True),
    ("queens", "run_queens", ["12"], False, None, True),
    ("rsg", "run_rsg", ["rsg.data"], False, None, False),
    ("binary-trees", "run_binarytrees_sequential", ["14"], True, None, True),
    ("fannkuch", "run_fannkuch", ["9"], False, None, True),
    ("fasta", "run_fasta", ["250000"], True, None, True),
    ("k-nucleotide", "run_knucleotide", ["knuc.dat"], True, None, True),
    ("mandelbrot", "run_mandelbrot_sequential", ["750"], False, None, True),
    ("meteor-contest", "run_meteorcontest", ["600"], True, None, True),
    ("n-body", "run_nbody", ["100000"], True, None, True),
    ("pidigits", "run_pidigits", ["7000"], False, None, True),
    ("reverse-complement", "run_reversecomplement", ["revcomp.dat"], False, None, True),
    ("spectral-norm", "run_spectralnorm", ["300"], False, None, True),
]

# jcon (Icon on the Java virtual machine; Icon 9.5, not Unicon): $JCON, else
# a built checkout beside icnc's (../jcon)
JCON = os.environ.get("JCON") or os.path.join(ROOT, "..", "jcon", "bin", "jcont")

# "base": icnc from another checkout (ICNC_BASE=/path/to/tree), for A/B runs
BASE = os.environ.get("ICNC_BASE")
AZ_ICONT = os.path.join(ICON_HOME, "bin", "icont")
# iconx first: its output is the reference the others are checked against
ALL_IMPLS = ["iconx"] + (["icon"] if os.path.exists(AZ_ICONT) else []) + ["iconc"] + \
            (["gcon"] if os.path.exists(GCON) else []) + \
            (["jcon"] if os.path.exists(JCON) else []) + \
            (["base"] if BASE else []) + ["icnc"]
IMPLS = ALL_IMPLS


class Timeout(Exception):
    pass


def execute(cmd, timeout, stdin=None, env=None):
    """Run cmd in its own process group; kill the whole group on timeout."""
    fin = open(os.path.join(WORK, stdin), "rb") if stdin else subprocess.DEVNULL
    p = subprocess.Popen(cmd, cwd=WORK, stdin=fin, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, env=env, start_new_session=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.communicate()
        raise Timeout()
    finally:
        if stdin:
            fin.close()
    return out, err, p.returncode


def setup():
    os.makedirs(WORK, exist_ok=True)
    for f in os.listdir(SRC):
        if f.endswith((".icn", ".data")):
            shutil.copy(os.path.join(SRC, f), WORK)
    shutil.copy(os.path.join(AZBENCH, "ipxref.icn"), os.path.join(WORK, "ipxref.icn"))
    shutil.copy(os.path.join(AZBENCH, "options.icn"), os.path.join(WORK, "options.icn"))
    # The Arizona benchmark support (post.icn) disables output and prints
    # implementation-specific timing and storage figures; use no-op stubs so
    # the program's real output can be compared.
    with open(os.path.join(WORK, "post.icn"), "w") as fh:
        fh.write("procedure Init__(prog)\nend\n\nprocedure Term__()\nend\n")
    # local libraries the benchmarks link, translated once for iconx
    execute(["unicon", "-c", "-s", "pool.icn", "shuffle.icn"], 300)
    execute(["icont", "-c", "-s", "post.icn", "options.icn"], 300)
    # ... and for Arizona Icon, in a directory of their own (its .u1/.u2
    # beside Unicon's .u would be linked by Unicon's icont too, which
    # refuses their ucode version); IPATH finds them (build)
    if os.path.exists(AZ_ICONT):
        az = os.path.join(WORK, "az")
        os.makedirs(az, exist_ok=True)
        for f in ("post.icn", "options.icn"):
            shutil.copy(os.path.join(WORK, f), az)
        execute(["sh", "-c", 'cd az && "$0" -c -s post.icn options.icn', AZ_ICONT], 300)
    # ipxref's standard input: a cross-referencing workload of 300 copies
    with open(os.path.join(AZBENCH, "ipxref.icn"), "rb") as fh:
        src = fh.read()
    with open(os.path.join(WORK, "ipxref.big"), "wb") as fh:
        fh.write(src * 300)
    for name, proc, args, uni, stdin, check in BENCHMARKS:
        with open(os.path.join(WORK, "b_%s.icn" % name.replace("-", "_")), "w") as fh:
            if proc is None:
                fh.write('$include "%s.icn"\n' % name)
            else:
                fh.write('global output\n$include "%s.icn"\n' % name)
                fh.write("procedure main(a)\n   output := &output\n   %s(a)\nend\n" % proc)


def build(name, uni, impl):
    src = "b_%s.icn" % name.replace("-", "_")
    exe = "%s.%s" % (name, impl)
    if os.path.exists(os.path.join(WORK, exe)):
        os.remove(os.path.join(WORK, exe))
    if impl == "icon":
        if uni:
            return None, 0.0, "Unicon syntax"
        cmd = [AZ_ICONT, "-s", "-o", exe, src]
    elif impl == "iconx":
        cmd = ["unicon" if uni else "icont", "-s", "-o", exe, src]
    elif impl == "iconc":
        cmd = ["unicon", "-C", "-s", "-o", exe, src] if uni else [ICONC_WRAP, "-s", "-o", exe, src]
    elif impl == "gcon":
        # gcon reads only .gcn files (its dialect of Icon 9.5, which an
        # Icon 9.5 program almost always is): the program and the files it
        # links, under that name; $include'd files keep theirs
        for f in os.listdir(WORK):
            if f.endswith(".icn"):
                shutil.copy(os.path.join(WORK, f), os.path.join(WORK, f[:-4] + ".gcn"))
        # gcon's library is its own, not the IPL: the IPL procedures the
        # programs link (printf, sort ...) come from Arizona Icon's, also
        # as .gcn (IPATH: below)
        ipl = os.path.join(WORK, "gcn-ipl")
        procs = os.path.join(ICON_HOME, "ipl", "procs")
        if not os.path.isdir(ipl) and os.path.isdir(procs):
            os.makedirs(ipl)
            for f in os.listdir(procs):
                if f.endswith(".icn"):
                    shutil.copy(os.path.join(procs, f), os.path.join(ipl, f[:-4] + ".gcn"))
        cmd = [GCON, "build", "-nographics", "-o", exe, src[:-4] + ".gcn"]
    elif impl == "jcon":
        if uni:
            return None, 0.0, "Unicon syntax"
        cmd = [JCON, "-u", "-o", exe, src]
    elif impl == "base":
        cmd = [os.path.join(BASE, "bin", "icnc"), "-unicon"] + (["-U"] if uni else []) + ["-o", exe, src]
    else:
        cmd = [ICNC, "-unicon"] + (["-U"] if uni else []) + ["-o", exe, src]
    # icnc translates with Unicon's icont, as the reference does: with an
    # Arizona Icon configured too, icnc's default icont is Arizona's, whose
    # ucode sees only Icon 9.5's built-ins (stat, for one, is Unicon's)
    env = dict(os.environ, ICNC_HOME=BASE if impl == "base" else ROOT, ICONC=ICONC_WRAP,
               ICNC_ICONT=os.path.join(UNICON_HOME, "bin", "icont"),
               IPATH=os.path.join(WORK, "az") if impl == "icon" else
                     os.path.join(WORK, "gcn-ipl") if impl == "gcon" else os.environ.get("IPATH", ""))
    t = time.time()
    try:
        out, err, rc = execute(cmd, 900, env=env)
    except Timeout:
        return None, 900.0, "build timed out"
    dt = time.time() - t
    if rc != 0 or not os.path.exists(os.path.join(WORK, exe)):
        lines = (err or out).decode("latin-1").strip().splitlines()
        return None, dt, lines[-1] if lines else "failed"
    return exe, dt, None


def run(exe, args, timeout, stdin=None):
    t = time.time()
    out, err, rc = execute(["/usr/bin/time", "-f", "%M", "./" + exe] + args, timeout, stdin)
    dt = time.time() - t
    lines = err.decode("latin-1").strip().splitlines()
    rss = int(lines[-1]) if lines and lines[-1].isdigit() else 0
    return out, dt, rss, rc


def make_data(exes):
    """Inputs for k-nucleotide and reverse-complement come from fasta."""
    fasta = exes.get(("fasta", "iconx"))
    if not fasta:
        return
    for fname, n in (("knuc.dat", "150000"), ("revcomp.dat", "1000000")):
        path = os.path.join(WORK, fname)
        if not os.path.exists(path):
            out, _, _, _ = run(fasta, [n], 600)
            with open(path, "wb") as fh:
                fh.write(out)


def log(msg):
    sys.stderr.write(msg + "\n")
    sys.stderr.flush()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--only")
    ap.add_argument("--timeout", type=int, default=300)
    ap.add_argument("--impls")
    args = ap.parse_args()
    global IMPLS
    if args.impls:
        IMPLS = [i for i in ALL_IMPLS if i in args.impls.split(",")]
    only = set(args.only.split(",")) if args.only else None
    benches = [b for b in BENCHMARKS if not only or b[0] in only or b[0] == "fasta"]

    setup()
    exes, builds = {}, {}
    for name, proc, bargs, uni, stdin, check in benches:
        for impl in IMPLS:
            exe, dt, err = build(name, uni, impl)
            builds[(name, impl)] = (dt, err)
            if exe:
                exes[(name, impl)] = exe
            log("built %-20s %-6s %s" % (name, impl, "%.1fs" % dt if exe else "FAILED: " + err))
    make_data(exes)

    results = {}
    for name, proc, bargs, uni, stdin, check in benches:
        if only and name not in only:
            continue
        ref = None
        for impl in IMPLS:
            exe = exes.get((name, impl))
            if not exe:
                results[(name, impl)] = ("build failed", None)
                continue
            try:
                out, _, _, rc = run(exe, bargs, args.timeout, stdin)
            except Timeout:
                results[(name, impl)] = ("timeout", None)
                log("ran   %-20s %-6s timeout" % (name, impl))
                continue
            if rc != 0:
                results[(name, impl)] = ("exit %d" % rc, None)
                log("ran   %-20s %-6s exit %d" % (name, impl, rc))
                continue
            differs = False
            if impl == "iconx":
                ref = out
            elif check and ref is not None and out != ref:
                if impl not in ("gcon", "icon"):
                    results[(name, impl)] = ("wrong output", None)
                    log("ran   %-20s %-6s wrong output" % (name, impl))
                    continue
                differs = True
            times, rss = [], 0
            try:
                for _ in range(args.runs):
                    _, dt, r, _ = run(exe, bargs, args.timeout, stdin)
                    times.append(dt)
                    rss = max(rss, r)
            except Timeout:
                results[(name, impl)] = ("timeout", None)
                continue
            results[(name, impl)] = (statistics.median(times), rss, differs)
            log("ran   %-20s %-6s %.3fs %d KB%s" % (name, impl, statistics.median(times), rss,
                                                     " (output differs)" if differs else ""))
    report(benches, results, builds, args, only)


def fmt_t(v):
    t = "%.3f" % v[0] if isinstance(v[0], float) else v[0]
    return t + (" †" if len(v) > 2 and v[2] else "")


def report(benches, results, builds, args, only):
    others = [i for i in IMPLS if i != "icnc"]
    print("# icnc benchmark results\n")
    print("Median wall time of %d runs (seconds); peak RSS in MB.  "
          "Speedup = other implementation's time / icnc time.\n" % args.runs)
    print("| benchmark | args | " + " | ".join(IMPLS) + " | " +
          " | ".join("icnc vs " + o for o in others) + " | " +
          " | ".join("RSS " + i for i in IMPLS) + " |")
    print("|---|---|" + "---:|" * (len(IMPLS) * 2 + len(others)))
    ratios = {o: [] for o in others}
    for name, proc, bargs, uni, stdin, check in benches:
        if only and name not in only:
            continue
        row = [name + (" (Unicon syntax)" if uni else ""),
               " ".join(bargs) + (" < " + stdin if stdin else "") + ("" if check else " \\*")]
        vals = {impl: results.get((name, impl), ("-", None)) for impl in IMPLS}
        row += [fmt_t(vals[impl]) for impl in IMPLS]
        n = vals.get("icnc", ("-",))[0]
        for o in others:
            x = vals[o][0]
            if isinstance(x, float) and isinstance(n, float):
                row.append("%.2fx" % (x / n))
                ratios[o].append(x / n)
            else:
                row.append("-")
        for impl in IMPLS:
            v = vals[impl]
            row.append("%.0f" % (v[1] / 1024) if isinstance(v[0], float) and v[1] else "-")
        print("| " + " | ".join(row) + " |")
    print()
    for o in others:
        if ratios[o]:
            print("Geometric mean speedup of icnc over %s: %.2fx (%d benchmarks)  " %
                  (o, statistics.geometric_mean(ratios[o]), len(ratios[o])))
    print("\n\\* output not compared: the program prints random results (Unicon seeds "
          "&random randomly at startup)  ")
    print("† output differs from the Unicon interpreter's (gcon and Arizona Icon implement Icon 9.5)")
    print("\nBuild times (s):\n")
    print("| benchmark | " + " | ".join(IMPLS) + " |")
    print("|---|" + "---:|" * len(IMPLS))
    for b in benches:
        name = b[0]
        r = [name]
        for impl in IMPLS:
            dt, err = builds.get((name, impl), (None, "-"))
            r.append("failed" if err else "%.1f" % dt)
        print("| " + " | ".join(r) + " |")
    print("\nBuild failures:\n")
    for (name, impl), (dt, err) in sorted(builds.items()):
        if err:
            print("- %s / %s: %s" % (name, impl, err))


if __name__ == "__main__":
    main()
