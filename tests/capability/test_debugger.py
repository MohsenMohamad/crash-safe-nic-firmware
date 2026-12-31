"""CAP-25. A replay runs in a child process, and docs/debugging.md stops there."""

SAMPLE = """\
#include <sys/wait.h>
#include <unistd.h>
__attribute__((noipa)) void write_register(unsigned address, unsigned value) {
    __asm__ volatile("" : : "r"(address), "r"(value));
}
int main(void) {
    const pid_t child = fork();
    if (child == 0) {
        write_register(4, 10);
        write_register(8, 20);
        _exit(3);
    }
    int status = 0;
    return waitpid(child, &status, 0) == child ? WEXITSTATUS(status) : 1;
}
"""


def test_cap_25_gdb(tool, tmp_path):
    (tmp_path / "sample.c").write_text(SAMPLE)
    built = tool("gcc-15", "-O2", "-g", "sample.c", "-o", "sample")
    assert built.returncode == 0, built.stdout

    def stop_at(address):
        steps = ("run", "print value", "backtrace 1")
        orders = ("set follow-fork-mode child", f"break write_register if address == {address}")
        given = [part for order in (*orders, *steps) for part in ("-ex", order)]
        return tool("gdb", "-quiet", "-batch", "-nx", *given, "./sample").stdout

    stopped = stop_at(8)
    assert "$1 = 20" in stopped
    assert "at sample.c:" in stopped
    assert "exited with code" not in stopped

    passed = stop_at(12)
    assert "exited with code 03" in passed
    assert "$1" not in passed
