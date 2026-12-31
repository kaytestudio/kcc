#!/usr/bin/env python3
"""Compiles the OpenZinc example with kcc for each CPU this machine can run,
uses it through a pseudo-terminal like a person would, and checks the screen.

Usage: run_openzinc.py <path to kcc> <path to libopenzinc.a>
"""
import fcntl, os, platform, pty, re, select, shutil, struct, subprocess, sys
import tempfile, termios, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ROWS, COLUMNS = 24, 80
TIMEOUT = 15


class Terminal:
    """Runs a program on a VT100 screen."""

    def __init__(self, program):
        self.cells = [[" "] * COLUMNS for _ in range(ROWS)]
        self.row = self.column = 0
        self.pending = b""
        self.raw = b""
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.environ["TERM"] = "vt100"
            os.environ.pop("LINES", None)
            os.environ.pop("COLUMNS", None)
            time.sleep(0.2)  # until the size is set
            os.execv(program, [program])
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLUMNS, 0, 0))

    def read(self, seconds):
        """Handles output for up to this long. Returns False at its end."""
        if not select.select([self.fd], [], [], seconds)[0]:
            return True
        try:
            data = os.read(self.fd, 65536)
        except OSError:
            data = b""
        self.raw += data
        self.pending += data
        while self.pending and self.step():
            pass
        return bool(data)

    def step(self):
        data = self.pending
        if data[0] != 0x1B:
            self.pending = data[1:]
            c = data[0]
            if c == 13:
                self.column = 0
            elif c == 10:
                if self.row == ROWS - 1:
                    self.cells = self.cells[1:] + [[" "] * COLUMNS]
                else:
                    self.row += 1
            elif c == 8:
                self.column = max(0, self.column - 1)
            elif c == 9:
                self.column = min(COLUMNS - 1, (self.column // 8 + 1) * 8)
            elif c >= 32:
                if self.column >= COLUMNS:
                    self.column = 0
                    self.row = min(ROWS - 1, self.row + 1)
                self.cells[self.row][self.column] = chr(c)
                self.column += 1
            return True
        match = re.match(rb"\x1b(?:\[([?0-9;]*)([@-~])|([()].)|([^\[()]))", data)
        if not match:
            return False
        self.pending = data[match.end():]
        if match.group(2):
            values = [int(v) if v.isdigit() else 0 for v in match.group(1).decode().split(";")]
            self.control(match.group(2).decode(), values)
        elif match.group(4) == b"M":
            if self.row == 0:
                self.cells = [[" "] * COLUMNS] + self.cells[:-1]
            else:
                self.row -= 1
        return True

    def control(self, command, values):
        first = values[0]
        if command == "H":
            self.row = min(ROWS, max(1, first)) - 1
            self.column = min(COLUMNS, max(1, values[1] if len(values) > 1 else 1)) - 1
        elif command == "A":
            self.row = max(0, self.row - max(1, first))
        elif command == "B":
            self.row = min(ROWS - 1, self.row + max(1, first))
        elif command == "C":
            self.column = min(COLUMNS - 1, self.column + max(1, first))
        elif command == "D":
            self.column = max(0, self.column - max(1, first))
        elif command == "J" or command == "K":
            here = self.row * COLUMNS + min(self.column, COLUMNS - 1)
            line = self.row * COLUMNS
            start = here if first == 0 else line if command == "K" else 0
            end = here + 1 if first == 1 else line + COLUMNS if command == "K" else ROWS * COLUMNS
            for i in range(start, end):
                self.cells[i // COLUMNS][i % COLUMNS] = " "

    def screen(self):
        return "\n".join("".join(row).rstrip() for row in self.cells)

    def expect(self, text, present=True):
        end = time.time() + TIMEOUT
        while (text in self.screen()) != present:
            if time.time() > end or not self.read(0.1):
                if (text in self.screen()) == present:
                    return
                raise AssertionError("%s on the screen: %r\n%s"
                                     % ("Not" if present else "Still", text, self.screen()))

    def send(self, keys):
        os.write(self.fd, keys.encode())

    def finish(self):
        """Waits for the program to end by itself. Returns its exit code."""
        end = time.time() + TIMEOUT
        while time.time() < end:
            running = self.read(0.1)
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                while self.read(0.1) and select.select([self.fd], [], [], 0)[0]:
                    pass
                self.pid = 0
                return os.WEXITSTATUS(status) if os.WIFEXITED(status) else -os.WTERMSIG(status)
            if not running:
                time.sleep(0.05)
        raise AssertionError("The program did not end\n" + self.screen())

    def close(self):
        if self.pid:
            os.kill(self.pid, 9)
            os.waitpid(self.pid, 0)
        os.close(self.fd)


def with_terminal(program, use):
    terminal = Terminal(program)
    try:
        use(terminal)
    finally:
        terminal.close()


# Keys as a VT100 sends them
ENTER, TAB, SPACE, DOWN, F10, CLOSE = "\r", "\t", " ", "\x1bOB", "\x1bOx", "\x04"


def expect_end(t, last_line):
    code = t.finish()
    if code != 0 or last_line not in t.raw.decode("latin-1"):
        raise AssertionError("Exit code %d instead of 0 with %r\n%s" % (code, last_line, t.screen()))


def use_demo(t):
    for text in "[KCC and OpenZinc]", "File", "Name:", "[ ] Shout", "Red", "Blue", "Greet":
        t.expect(text)
    t.send("Anna\x7f\x7f" + "a")  # with a modern Backspace key
    t.expect("Name: [Ana ")
    t.send(TAB + SPACE)
    t.expect("[X] Shout")
    t.send(TAB + DOWN + SPACE + TAB + ENTER)
    t.expect("Hello, Ana!!!")
    t.send(F10 + ENTER)
    t.expect("About")
    t.send(ENTER)
    t.expect("Compiled by kcc")
    t.send(ENTER)
    t.expect("Compiled by kcc", False)
    t.send(F10 + ENTER)
    t.expect("Quit")
    t.send(DOWN + ENTER)
    expect_end(t, "Greeted Ana 1 times, color blue")


def use_api(t):
    for number in 1, 2:
        t.expect("Round %d]" % number)
        t.expect("Second line")
        t.expect("[Second]")
        t.send(ENTER)
        t.expect("Second line", False)
        t.send(TAB + ENTER)
        t.expect("[Renamed]")
        t.expect("Changed")
        t.expect("[ ] Box")
        t.send(TAB + SPACE)
        t.expect("[X] Box")
        t.send(CLOSE)
        t.expect("[Renamed]", False)
        t.send(CLOSE)
    expect_end(t, "Round 2: 0 wrong, notes Changed")


def use_native(t):
    for text in "[Native window]", "Hello from C++", "2.5":
        t.expect(text)
    t.send(CLOSE)
    expect_end(t, "")


def run(command):
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            stdin=subprocess.DEVNULL, universal_newlines=True)
    return result.returncode, result.stdout


def build(command):
    code, output = run(command)
    if code:
        raise AssertionError("%s\n%s" % (" ".join(command), output))


def cpus():
    if platform.system() != "Darwin":
        return [platform.machine().replace("aarch64", "arm64").replace("amd64", "x86_64")]
    found = [cpu for cpu in ("arm64", "x86_64")
             if run(["/usr/bin/arch", "-" + cpu, "/usr/bin/true"])[0] == 0]
    if "x86_64" not in found:
        print("Rosetta is not installed: x86_64 programs are not tested")
    return found


def main():
    kcc, library = (os.path.abspath(path) for path in sys.argv[1:3])
    mac = platform.system() == "Darwin"
    include = os.path.join(os.path.dirname(os.path.dirname(library)), "include")
    libraries = ["-L", os.path.dirname(library), "-lopenzinc", "-lncurses",
                 "-lc++" if mac else "-lstdc++"]
    tests = [("examples/openzinc_demo.c", use_demo), ("tests/openzinc/api.c", use_api),
             ("tests/openzinc/native.cpp", use_native)]
    failures = 0
    work = tempfile.mkdtemp()
    try:
        for cpu in cpus():
            for source, use in tests:
                name = "%s (%s)" % (source, cpu)
                program = os.path.join(work, use.__name__ + cpu)
                if source.endswith(".cpp"):
                    command = ["c++"] + (["-arch", cpu] if mac else []) + [
                        "-std=gnu++98", "-w", "-DZIL_CURSES", "-DZIL_KCC"]
                else:
                    command = [kcc, "-arch", cpu]
                try:
                    build(command + ["-I", include, "-o", program, os.path.join(ROOT, source)] + libraries)
                    with_terminal(program, use)
                    if use is use_api:
                        code, output = run([program])
                        if (code, output) != (3, "no terminal\n"):
                            raise AssertionError("Without a terminal: %d %r" % (code, output))
                    print("ok: " + name)
                except AssertionError as error:
                    failures += 1
                    print("FAIL: %s: %s" % (name, error))
    finally:
        shutil.rmtree(work)
    if failures:
        sys.exit("%d failed" % failures)
    print("All programs passed")


if __name__ == "__main__":
    main()
