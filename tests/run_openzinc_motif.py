#!/usr/bin/env python3
"""Compiles the OpenZinc examples with kcc against the graphical library, for
each CPU this machine can run, and uses them with mouse and keyboard on an
invisible X11 screen (Xvfb). Nothing appears on the real screen.

Usage: run_openzinc_motif.py <path to kcc> <path to libopenzinc-motif.a> <include folder>...
Exit code 77 means it was skipped because Xvfb or twm is not installed.
"""
import os, platform, secrets, shutil, socket, subprocess, sys, tempfile, time

from run_openzinc import ROOT, build, cpus, run

MAC = platform.system() == "Darwin"
TOOLS = os.environ.get("PATH", "") + ":/opt/X11/bin"
TIMEOUT = 40

DEMO, ROUND, RENAMED = "KCC and OpenZinc", "Round %d", "Renamed"

# Each program: source, what to do, how its output must end
PROGRAMS = [
    ("examples/openzinc_demo.c",
     ["wait", DEMO, "click", DEMO, 150, 78, "type", "Annb", "key", "BackSpace", "type", "a",
      "click", DEMO, 29, 140, "click", DEMO, 60, 240, "click", DEMO, 70, 355,
      "click", DEMO, 23, 16, "click", DEMO, 23, 41, "wait", "About", "click", "About", 84, 104, "gone", "About",
      "click", DEMO, 23, 16, "click", DEMO, 23, 65, "gone", DEMO],
     "Greeted Anna 1 times, color blue\n"),
    ("tests/openzinc/api.c",
     [action for number in (1, 2) for action in
      ["wait", ROUND % number, "wait", "Second", "click", "Second", 60, 45, "gone", ROUND % number,
       "click", "Second", 60, 107, "wait", RENAMED, "click", RENAMED, 22, 201,
       "close", RENAMED, "gone", RENAMED, "close", "Second"]] + ["gone", "Second"],
     "Round 1: 0 wrong, notes Changed\nRound 2: 0 wrong, notes Changed\n"),
    ("tests/openzinc/native.cpp",
     ["wait", "Native window", "close", "Native window", "gone", "Native window"], ""),
]


def start_screen(work):
    """Starts Xvfb, on this computer only and with a one-time key, and a window manager."""
    tools = [shutil.which(name, path=TOOLS) for name in ("Xvfb", "twm", "xauth")]
    if not all(tools):
        print("Skipped: needs Xvfb, twm and xauth")
        sys.exit(77)
    # Far apart, so that two tests starting together don't pick the same one
    for number in range(80 + os.getpid() % 400, 600):
        with socket.socket() as probe:
            if probe.connect_ex(("127.0.0.1", 6000 + number)) != 0:
                break
    display = "127.0.0.1:%d" % number
    key = os.path.join(work, "key")
    os.close(os.open(key, os.O_CREAT | os.O_WRONLY, 0o600))
    os.environ.update(DISPLAY=display, XAUTHORITY=key)
    build([tools[2], "-q", "add", display, ".", secrets.token_hex(16)])
    settings = os.path.join(work, "twmrc")
    with open(settings, "w") as file:
        file.write("RandomPlacement\nNoGrabServer\n")
    quiet = dict(stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    # macOS doesn't let a normal user make X11's socket folder, so use the network
    server = subprocess.Popen([tools[0], ":%d" % number, "-screen", "0", "1000x700x24", "-auth", key,
                               "-nolisten", "unix", "-nolisten", "local", "-nolisten", "inet6",
                               "-listen", "tcp"], **quiet)
    end = time.time() + 20
    while time.time() < end:
        with socket.socket() as probe:
            if probe.connect_ex(("127.0.0.1", 6000 + number)) == 0:
                break
        time.sleep(0.1)
    return [server, subprocess.Popen([tools[1], "-f", settings], **quiet)]


def use(program, driver, actions, last_lines):
    process = subprocess.Popen([program], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, universal_newlines=True)
    try:
        code, output = run([driver] + [str(action) for action in actions])
        if code:
            raise AssertionError(output)
        output = process.communicate(timeout=TIMEOUT)[0]
    except subprocess.TimeoutExpired:
        raise AssertionError("The program did not end")
    finally:
        process.kill()
        process.wait()
    if process.returncode != 0 or output != last_lines:
        raise AssertionError("Exit code %d and output %r" % (process.returncode, output))


def test(cpu):
    kcc, library = (os.path.abspath(path) for path in sys.argv[1:3])
    includes = [os.path.join(os.path.dirname(os.path.dirname(library)), "include")] + sys.argv[3:]
    folders = [os.path.dirname(library)] + (["/opt/X11/lib"] if MAC else [])
    libraries = ["-L" + folder for folder in folders] + [
        "-lopenzinc-motif", "-lXm", "-lXmu", "-lXt", "-lXext", "-lX11"] + (
        ["-liconv", "-lc++"] if MAC else ["-lstdc++"])
    failures = 0
    started = []
    work = tempfile.mkdtemp()
    try:
        started = start_screen(work)
        driver = os.path.join(work, "xdriver")
        build(["cc", "-o", driver, os.path.join(ROOT, "tests/openzinc/xdriver.c")]
              + (["-I/opt/X11/include", "-L/opt/X11/lib"] if MAC else []) + ["-lX11", "-lXtst"])
        for source, actions, last_lines in PROGRAMS:
            name = "%s (%s)" % (source, cpu)
            program = os.path.join(work, os.path.basename(source) + "-" + cpu)
            if source.endswith(".cpp"):
                command = ["c++"] + (["-arch", cpu] if MAC else []) + ["-std=gnu++98", "-w", "-DZIL_KCC"]
            else:
                command = [kcc, "-arch", cpu]
            for folder in includes if source.endswith(".cpp") else includes[:1]:
                command += ["-I", folder]
            try:
                build(command + ["-o", program, os.path.join(ROOT, source)] + libraries)
                use(program, driver, actions, last_lines)
                if source.endswith("api.c"):
                    shown = os.environ.pop("DISPLAY")
                    code, output = run([program])
                    os.environ["DISPLAY"] = shown
                    if (code, output) != (3, "no terminal\n"):
                        raise AssertionError("Without a screen: %d %r" % (code, output))
                print("ok: " + name)
            except AssertionError as error:
                failures += 1
                print("FAIL: %s: %s" % (name, error))
    finally:
        for process in reversed(started):
            process.terminate()
            process.wait()
        shutil.rmtree(work)
    return failures


def main():
    # One process per CPU, each with its own screen
    if os.environ.get("KCC_TEST_CPU"):
        sys.exit(1 if test(os.environ["KCC_TEST_CPU"]) else 0)
    tests = [subprocess.Popen([sys.executable] + sys.argv, env=dict(os.environ, KCC_TEST_CPU=cpu))
             for cpu in cpus()]
    codes = [process.wait() for process in tests]
    if 77 in codes:
        sys.exit(77)
    if any(codes):
        sys.exit("Some programs failed")
    print("All programs passed")


if __name__ == "__main__":
    main()
