"""Tests for the native Python tracer (0.9.0) and the Python client
additions that use it. Stdlib unittest only.

Run from the repo root:  python3 -m unittest discover -s python/tests -v
The tracer is stdlib-only (sys.settrace + AST instrumentation); the
client functions go through the Node CLI (--lang python).
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from iroh import trace_python, trace_python_file, scan_python  # noqa: E402
from iroh.trace import trace_code, trace_file, main  # noqa: E402


def _events_of(code, **kwargs):
    events, error = trace_code(code, **kwargs)
    assert error is None, error
    return events


class TestTracer(unittest.TestCase):
    def test_factorial_calls_returns_and_depth(self):
        events = _events_of(
            "def factorial(n):\n"
            "    if n == 0:\n"
            "        return 1\n"
            "    return n * factorial(n - 1)\n"
            "\n"
            "factorial(3)\n"
        )
        calls = [e for e in events if e["event"] == "FUNCTION_CALL"]
        self.assertEqual([c["arguments"] for c in calls], [[3], [2], [1], [0]])
        self.assertEqual([c["indent"] for c in calls], [0, 1, 2, 3])
        self.assertEqual([c["name"] for c in calls], ["factorial"] * 4)
        returns = [e for e in events if e["event"] == "FUNCTION_CALL_END"]
        self.assertEqual([r["return"] for r in returns], [1, 1, 2, 6])
        # The if test fired 4 times: once true (n == 0), three times false.
        tests = [e for e in events if e["event"] == "IF_TEST"]
        self.assertEqual(len(tests), 4)
        self.assertEqual([t["value"] for t in tests], [False, False, False, True])

    def test_hot_loop_events(self):
        events = _events_of(
            "total = 0\n"
            "for i in range(150):\n"
            "    total += i\n"
        )
        loop_tests = [e for e in events if e["event"] == "LOOP_TEST"]
        self.assertEqual(len(loop_tests), 151)  # 150 true + 1 final false
        self.assertEqual(sum(1 for e in loop_tests if e["value"] is True), 150)
        self.assertEqual(len([e for e in events if e["event"] == "LOOP_ENTER"]), 1)
        enters = [e for e in events if e["event"] == "LOOP_ENTER"]
        self.assertEqual(enters[0]["kind"], "For")

    def test_while_loop_events(self):
        events = _events_of(
            "i = 0\n"
            "s = 0\n"
            "while i < 5:\n"
            "    s += i\n"
            "    i += 1\n"
        )
        loop_tests = [e for e in events if e["event"] == "LOOP_TEST"]
        self.assertEqual(len(loop_tests), 6)  # 5 true + 1 false
        self.assertEqual(len([e for e in events if e["event"] == "LOOP_ENTER"]), 1)

    def test_zero_iteration_loop(self):
        events = _events_of("for i in range(0):\n    print(i)\n")
        loop_tests = [e for e in events if e["event"] == "LOOP_TEST"]
        self.assertEqual(len(loop_tests), 1)
        self.assertIs(loop_tests[0]["value"], False)
        self.assertEqual([e for e in events if e["event"] == "LOOP_ENTER"], [])

    def test_caught_exception_emits_catch_enter(self):
        events = _events_of(
            "try:\n"
            "    raise ValueError('boom')\n"
            "except ValueError:\n"
            "    x = 1\n"
        )
        catches = [e for e in events if e["event"] == "CATCH_ENTER"]
        self.assertEqual(len(catches), 1)

    def test_uncaught_exception_returns_error(self):
        events, error = trace_code("raise RuntimeError('kaboom')\n")
        self.assertIsNotNone(error)
        self.assertEqual(error["name"], "RuntimeError")
        self.assertEqual(error["message"], "kaboom")
        self.assertEqual(events, [])

    def test_program_stdout_goes_to_stderr_not_the_event_stream(self):
        proc = subprocess.run(
            [sys.executable, "-m", "iroh.trace", "-c", "print('hello')"],
            capture_output=True, text=True, cwd=str(Path(__file__).resolve().parent.parent),
            env={**os.environ, "PYTHONPATH": str(Path(__file__).resolve().parent.parent)},
        )
        self.assertEqual(proc.returncode, 0)
        lines = [json.loads(l) for l in proc.stdout.splitlines() if l.strip()]
        self.assertTrue(all(l["type"] in ("event", "result") for l in lines))
        self.assertEqual(lines[-1], {"type": "result", "value": None})
        self.assertIn("hello", proc.stderr)

    def test_trace_file(self):
        with tempfile.NamedTemporaryFile("w", suffix=".py", delete=False) as f:
            f.write("def add(a, b):\n    return a + b\n\nadd(1, 2)\n")
            name = f.name
        try:
            events, error = trace_file(name)
            self.assertIsNone(error)
            calls = [e for e in events if e["event"] == "FUNCTION_CALL"]
            self.assertEqual([c["arguments"] for c in calls], [[1, 2]])
        finally:
            os.unlink(name)

    def test_events_filter(self):
        events = _events_of(
            "def f():\n    return 1\n\nf()\n", events=["CALL"]
        )
        self.assertTrue(all(e["category"] == "CALL" for e in events))
        self.assertTrue(any(e["event"] == "FUNCTION_CALL" for e in events))
        self.assertFalse(any(e["event"] == "FUNCTION_ENTER" for e in events))

    def test_generator_traced_as_one_call(self):
        # A generator yielding 3 values is ONE call, not four: the
        # "return" event settrace fires per yield must not emit a
        # CALL_END/LEAVE pair, and each resume must not re-emit CALL.
        events = _events_of(
            "def gen(n):\n"
            "    for i in range(n):\n"
            "        yield i * 2\n"
            "total = 0\n"
            "for v in gen(3):\n"
            "    total += v\n"
        )
        calls = [e for e in events if e["event"] == "FUNCTION_CALL"]
        self.assertEqual([c["name"] for c in calls], ["gen"])
        ends = [e for e in events if e["event"] == "FUNCTION_CALL_END"]
        self.assertEqual(len(ends), 1)
        # While the generator is suspended it is not on the stack: a
        # call made between two yields has indent 0, not 1.
        events = _events_of(
            "def gen():\n"
            "    yield 1\n"
            "def h():\n"
            "    return 5\n"
            "g = gen()\n"
            "next(g)\n"
            "h()\n"
        )
        h_call = [e for e in events
                  if e["event"] == "FUNCTION_CALL" and e["name"] == "h"][0]
        self.assertEqual(h_call["indent"], 0)

    def test_generator_that_raises_closes(self):
        events = _events_of(
            "def gen():\n"
            "    yield 1\n"
            "    raise ValueError('x')\n"
            "try:\n"
            "    for v in gen():\n"
            "        pass\n"
            "except ValueError:\n"
            "    pass\n"
        )
        calls = [e for e in events if e["event"] == "FUNCTION_CALL"]
        ends = [e for e in events if e["event"] == "FUNCTION_CALL_END"]
        self.assertEqual(len(calls), 1)
        self.assertEqual(len(ends), 1)

    def test_kwonly_args_do_not_crash_and_are_reported(self):
        # co_varnames is positional, kwonly, *args, **kwargs — the old
        # code read *args at index nargs, which is a kwonly arg, and
        # raised TypeError: 'int' object is not iterable.
        events = _events_of(
            "def f(a, b=2, *args, c, **kw):\n"
            "    return a\n"
            "f(1, 3, 4, c=5, d=6)\n"
        )
        calls = [e for e in events if e["event"] == "FUNCTION_CALL"]
        self.assertEqual([c["arguments"] for c in calls],
                         [[1, 3, 4, {"c": 5, "d": 6}]])

    def test_return_indent_matches_call_indent(self):
        # The return event belongs to the frame's own depth — the
        # call's indent, not the depth while the frame was running.
        events = _events_of(
            "def f(a):\n"
            "    return a\n"
            "def g():\n"
            "    return f(1)\n"
            "g()\n"
        )
        calls = {e["name"]: e["indent"] for e in events
                 if e["event"] == "FUNCTION_CALL"}
        ends = {e["name"]: e["indent"] for e in events
                if e["event"] == "FUNCTION_CALL_END"}
        self.assertEqual(calls, ends)
        self.assertEqual(calls, {"g": 0, "f": 1})

    def test_sibling_import_resolves(self):
        # CPython puts the script's directory at sys.path[0]; the
        # tracer execs in-process, so it must do the same, or a program
        # importing a sibling module fails under the tracer only.
        import sys as _sys
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "helper.py"), "w") as f:
                f.write("def answer():\n    return 42\n")
            main = os.path.join(d, "main.py")
            with open(main, "w") as f:
                f.write("from helper import answer\nprint(answer())\n")
            before = list(_sys.path)
            events, error = trace_file(main)
            self.assertIsNone(error)
            self.assertEqual(list(_sys.path), before)  # restored
            # helper.py is another file, so its functions run untraced
            # and the trace is empty — the point is that the import
            # works at all instead of ModuleNotFoundError.
            self.assertEqual(events, [])

    def test_hashes_are_deterministic(self):
        code = "for i in range(3):\n    pass\n"
        first = _events_of(code)
        second = _events_of(code)
        self.assertEqual(first, second)

    def test_matmult_augassign_reports_at_op(self):
        events = _events_of(
            "class M:\n"
            "    def __init__(self):\n"
            "        self.v = 2\n"
            "    def __imatmul__(self, other):\n"
            "        self.v *= other\n"
            "        return self\n"
            "\n"
            "m = M()\n"
            "m @= 3\n"
        )
        assigns = [e for e in events if e["event"] == "ASSIGN" and e["name"] == "m"]
        self.assertEqual([a["op"] for a in assigns], ["=", "@="])

    def test_mixed_chain_assign_reports_the_name_target(self):
        events = _events_of(
            "class O:\n"
            "    pass\n"
            "\n"
            "o = O()\n"
            "a = o.x = 5\n"
        )
        assigns = [e for e in events if e["event"] == "ASSIGN"]
        by_name = {a["name"]: a for a in assigns}
        self.assertIn("a", by_name)
        self.assertEqual(by_name["a"]["value"], 5)
        # The attribute target itself stays uninstrumented.
        self.assertNotIn("o.x", by_name)

    def test_same_name_assignments_on_one_line_have_distinct_hashes(self):
        events = _events_of("x = 1; x = 2\n")
        assigns = [e for e in events if e["event"] == "ASSIGN"]
        self.assertEqual(len(assigns), 2)
        self.assertNotEqual(assigns[0]["hash"], assigns[1]["hash"])

    def test_ctypes_structure_class_body(self):
        # Regression: the AST hooks are injected as bare names into the
        # target program; when they carried a ``__`` prefix, CPython
        # name-mangled them inside class definitions and any class-body
        # assignment died with NameError (_ClassName__iroh_assign) —
        # a ctypes.Structure subclass with _fields_ was the case that
        # surfaced it. The trace must complete, the class must work,
        # and the class-body ASSIGN hook must have fired.
        events = _events_of(
            "import ctypes\n"
            "class Point(ctypes.Structure):\n"
            "    _fields_ = [(\"x\", ctypes.c_int), (\"y\", ctypes.c_int)]\n"
            "\n"
            "p = Point(3, 4)\n"
            "total = p.x + p.y\n"
        )
        assigns = [e for e in events
                   if e["event"] == "ASSIGN" and e.get("name") == "_fields_"]
        self.assertEqual(len(assigns), 1)


class TestDunderAssignments(unittest.TestCase):
    """Double-underscore (name-mangled) variables under the tracer —
    the shape that made whole Cell-DNA modules (dispatcher.py et al.)
    un-scannable in the field. The inserted assign hook reads the
    target by its bare name; the compiler mangles that read exactly
    as it mangles the original target, so the two stay consistent.
    The ASSIGN event carries the RAW (unmangled) name as written."""

    def test_dunder_assignments_in_methods_and_class_body(self):
        events = _events_of(
            "class Wallet:\n"
            "    __stash = 7\n"
            "    def __init__(self):\n"
            "        __local = 1\n"
            "        __local += 2\n"
            "        self.total = __local\n"
            "    def bump(self):\n"
            "        __n: int = 40\n"
            "        __n += 2\n"
            "        return __n\n"
            "\n"
            "w = Wallet()\n"
            "result = (w.total, w.bump(), Wallet._Wallet__stash)\n"
        )
        assigns = [e for e in events if e["event"] == "ASSIGN"]
        by_name = {}
        for a in assigns:
            by_name.setdefault(a["name"], []).append(a)
        # Class-level dunder, method-local dunder (plain + augmented),
        # annotated dunder — all fire, all under the raw name.
        self.assertEqual(by_name["__stash"][0]["value"], 7)
        self.assertEqual([a["value"] for a in by_name["__local"]], [1, 3])
        self.assertEqual([a["value"] for a in by_name["__n"]], [40, 42])
        self.assertEqual(by_name["result"][0]["value"], [3, 42, 7])

    def test_dunder_in_nested_class(self):
        events = _events_of(
            "class Outer:\n"
            "    class Inner:\n"
            "        __x = 5\n"
            "    def read(self):\n"
            "        return Outer.Inner._Inner__x\n"
            "\n"
            "v = Outer().read()\n"
        )
        assigns = [e for e in events
                   if e["event"] == "ASSIGN" and e.get("name") == "__x"]
        self.assertEqual(len(assigns), 1)
        self.assertEqual(assigns[0]["value"], 5)


class TestHookNamespaceCollisions(unittest.TestCase):
    """The hooks ride into the target as attribute calls on ONE
    injected registry object whose name is chosen absent from the
    target source. A target that binds the old bare hook names
    (_iroh_assign, _iroh_loop_test, ...) — at module level or in an
    executing class body — must not crash the trace, lose events, or
    change the program's semantics. (Before the registry, a module-
    level ``_iroh_assign = 12345`` killed the traced program with
    TypeError at its first assignment, and a target-defined
    ``_iroh_loop_test`` returning False silently stopped a while
    loop from ever running.)"""

    def test_module_level_assign_shadowing_does_not_crash(self):
        events = _events_of(
            "_iroh_assign = 12345\n"
            "x = 1\n"
            "x += 2\n"
        )
        assigns = [e for e in events
                   if e["event"] == "ASSIGN" and e.get("name") == "x"]
        self.assertEqual([a["value"] for a in assigns], [1, 3])

    def test_module_level_loop_test_shadowing_keeps_semantics(self):
        events = _events_of(
            "def _iroh_loop_test(hash_, value):\n"
            "    return False\n"
            "\n"
            "i = 0\n"
            "while i < 3:\n"
            "    i += 1\n"
        )
        loop_tests = [e for e in events if e["event"] == "LOOP_TEST"]
        # The real hook saw all 4 tests (3 true + the final false);
        # the target's own _iroh_loop_test was never consulted.
        self.assertEqual(len(loop_tests), 4)
        self.assertEqual(sum(1 for e in loop_tests if e["value"] is True), 3)

    def test_def_assign_shadowing_keeps_events(self):
        events = _events_of(
            "def _iroh_assign(*a, **k):\n"
            "    return None\n"
            "\n"
            "y = 10\n"
            "y = 20\n"
        )
        assigns = [e for e in events
                   if e["event"] == "ASSIGN" and e.get("name") == "y"]
        self.assertEqual([a["value"] for a in assigns], [10, 20])

    def test_class_body_shadowing_does_not_crash(self):
        events = _events_of(
            "class C:\n"
            "    _iroh_assign = 999\n"
            "    __x = 5\n"
            "    def get(self):\n"
            "        return C.__x\n"
            "\n"
            "v = C().get()\n"
        )
        assigns = [e for e in events
                   if e["event"] == "ASSIGN" and e.get("name") == "__x"]
        self.assertEqual(len(assigns), 1)
        self.assertEqual(assigns[0]["value"], 5)


class TestArgv(unittest.TestCase):
    """sys.argv: the tracer execs in-process, so it must hand the
    program its own vector. Before the argv parameter existed the
    program saw the *host's* argv — an argv-driven CLI read the
    tracer's arguments, found no command it recognised, and exited 2
    without doing any work (the retrieve.py scan artifact)."""

    # The retrieve.py shape: main(sys.argv), a query command that
    # loops over its words, return 2 for a missing/unknown command.
    _CLI_TARGET = (
        "import sys\n"
        "\n"
        "def main(argv):\n"
        "    if len(argv) < 2:\n"
        "        return 2\n"
        "    if argv[1] == 'query':\n"
        "        total = 0\n"
        "        for w in argv[2:]:\n"
        "            total += len(w)\n"
        "        return 0\n"
        "    return 2\n"
        "\n"
        "if __name__ == '__main__':\n"
        "    sys.exit(main(sys.argv))\n"
    )

    def _write_target(self, code=None):
        f = tempfile.NamedTemporaryFile("w", suffix=".py", delete=False)
        f.write(self._CLI_TARGET if code is None else code)
        f.close()
        self.addCleanup(os.unlink, f.name)
        return f.name

    def _seen_argv(self, events):
        assigns = [e for e in events
                   if e["event"] == "ASSIGN" and e["name"] == "seen"]
        self.assertEqual(len(assigns), 1)
        return assigns[0]["value"]

    def test_argv_identity(self):
        events = _events_of("import sys\nseen = list(sys.argv)\n",
                            argv=["prog.py", "query", "x"])
        self.assertEqual(self._seen_argv(events), ["prog.py", "query", "x"])
        # Default for a file run: [filename], the vector
        # `python3 prog.py` hands the program.
        events = _events_of("import sys\nseen = list(sys.argv)\n",
                            filename="prog.py")
        self.assertEqual(self._seen_argv(events), ["prog.py"])
        # Default for a -c run: ["-c"], CPython's convention there.
        events = _events_of("import sys\nseen = list(sys.argv)\n")
        self.assertEqual(self._seen_argv(events), ["-c"])

    def test_argv_restored(self):
        before = sys.argv
        snapshot = list(sys.argv)
        _events_of("import sys\nseen = list(sys.argv)\n",
                   argv=["prog.py", "query", "x"])
        self.assertIs(sys.argv, before)
        self.assertEqual(sys.argv, snapshot)
        # Restored even when the program exits mid-run: the swap
        # lives in the same finally as settrace/stdout/path.
        events, error = trace_code("import sys\nsys.exit(3)\n",
                                   argv=["prog.py"])
        self.assertEqual(error["name"], "SystemExit")
        self.assertIs(sys.argv, before)

    def test_argv_driven_cli_shape(self):
        name = self._write_target()
        # With an explicit argv the traced run does the command's
        # work — before the fix this was impossible: the program saw
        # the tracer's argv and exited 2 at the door.
        events, error = trace_file(name, argv=[name, "query", "hello"])
        self.assertIsNone(error)
        self.assertTrue(any(e["event"] == "LOOP_ENTER" for e in events))
        # With no argv the SystemExit 2 is the program's *own*
        # no-command exit — exactly what bare `python3 prog.py`
        # does — pinned here as correct behaviour, not a tracer
        # error.
        events, error = trace_file(name)
        self.assertEqual(error, {"name": "SystemExit",
                                 "message": "exit code 2"})

    def test_cli_passthrough(self):
        import contextlib
        import io
        name = self._write_target()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = main([name, "query", "x"])
        self.assertEqual(rc, 0)
        lines = [json.loads(l) for l in out.getvalue().splitlines()
                 if l.strip()]
        self.assertEqual(lines[-1], {"type": "result", "value": None})
        # Tracer flags before the file still parse, and a target
        # flag after the file reaches the program (REMAINDER does
        # not hand it to the tracer's argparse).
        dash = self._write_target(
            "import sys\n"
            "sys.exit(0 if sys.argv[1:] == ['--flag'] else 2)\n")
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = main(["--events", "ALL", dash, "--flag"])
        self.assertEqual(rc, 0)


class TestClient(unittest.TestCase):
    def test_trace_python_via_cli(self):
        events, result = trace_python(
            "def factorial(n):\n"
            "    if n == 0:\n"
            "        return 1\n"
            "    return n * factorial(n - 1)\n"
            "\n"
            "factorial(3)\n"
        )
        self.assertIsNone(result)  # Python programs have no completion value
        calls = [e for e in events if e["event"] == "FUNCTION_CALL"]
        self.assertEqual([c["arguments"] for c in calls], [[3], [2], [1], [0]])

    def test_trace_python_file_via_cli(self):
        with tempfile.NamedTemporaryFile("w", suffix=".py", delete=False) as f:
            f.write("total = 0\nfor i in range(150):\n    total += i\n")
            name = f.name
        try:
            events, result = trace_python_file(name)
            self.assertIsNone(result)
            loop_tests = [e for e in events if e["event"] == "LOOP_TEST"]
            self.assertEqual(len(loop_tests), 151)
        finally:
            os.unlink(name)

    def test_scan_python_via_cli(self):
        doc = scan_python(
            "total = 0\nfor i in range(150):\n    total += i\n"
        )
        self.assertEqual(doc["summary"]["language"], "python")
        codes = [f["code"] for f in doc["findings"]]
        self.assertIn("HOT_LOOP", codes)
        hot = [f for f in doc["findings"] if f["code"] == "HOT_LOOP"][0]
        self.assertEqual(hot["evidence"]["iterations"], 150)
        self.assertEqual(set(doc["vectors"]["names"]),
                         {"calls", "depth", "repeat", "imbalance", "mix", "coverage"})



class TestSetDeterminism(unittest.TestCase):
    # NVIDIA-upgrade programme (27 Dec 2026): set values must be
    # emitted in a stable order, not hash-randomised order.
    def test_set_values_sorted_by_repr(self):
        events, _ = trace_python(
            "s = {'alpha', 'beta', 'gamma', 'delta', 'epsilon'}\n"
        )
        assigns = [e for e in events
                   if e.get("event") == "ASSIGN" and e.get("value")]
        vals = [e["value"] for e in assigns
                if isinstance(e.get("value"), list)]
        self.assertTrue(vals)
        for v in vals:
            self.assertEqual(v, sorted(v, key=repr))


if __name__ == "__main__":
    unittest.main()
