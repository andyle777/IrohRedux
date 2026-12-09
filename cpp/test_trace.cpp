// End-to-end behavioural tests for the native C++ trace runtime
// (iroh_trace_rt.cpp), driven through iroh::native::Tracer.
//
// The cases are drawn from the JavaScript suite (tests/native.test.js)
// and from reference traces produced by the JS runtime itself, so the
// native runtime is checked against the same inputs and the same
// expected event behaviour as the oracle:
//
//   - factorial: tests/native.test.js CPP_FACTORIAL, verbatim. The JS
//     suite asserts CALL names [main, factorial(int) x4] and CALL
//     indents [0,1,2,3,4]; both are asserted here, plus the full
//     event skeleton.
//   - deep recursion: tests/native.test.js CPP_DEEP; the JS suite's
//     DEEP_RECURSION evidence is maxDepth 31, asserted here as the
//     maximum FUNCTION_ENTER indent.
//   - name resolution and the std:: filter: the names.cpp and
//     overload.cpp programs from tests/native.test.js.
//   - void function: the JS runtime emits FUNCTION_LEAVE (and no
//     FUNCTION_RETURN) for a function that falls off its end; the
//     native runtime must do the same.
//
// Known, deliberate divergences from the JS runtime (asserted as the
// current behaviour, not hidden):
//   - JS emits FUNCTION_RETURN (with the value) when a return
//     statement fires; -finstrument-functions cannot observe return
//     statements or values, so the native runtime emits FUNCTION_LEAVE
//     for every exit and never emits FUNCTION_RETURN.
//   - JS emits no LEAVE/RETURN for a frame exited by a propagating
//     exception (only FUNCTION_CALL_END). The GCC exit hooks DO fire
//     during C++ exception unwinding, so native frames exited by an
//     exception still get a FUNCTION_LEAVE. The hook cannot tell an
//     unwind exit from a normal one. Pairing holds either way, which
//     is what analyze.js relies on (ENTER closes with LEAVE or
//     RETURN, matched by indent).
//   - Indent origin: JS indents are relative to the PROGRAM frame
//     (top-level call FUNCTION_CALL at indent 1, FUNCTION_ENTER at
//     indent 2); native indents are call depth with main at 0, as
//     asserted by tests/native.test.js. Within a frame the relations
//     match: LEAVE indent == ENTER indent, CALL_END pairs with CALL.
//
// Build & run:  g++ -std=c++17 -Wall -Wextra test_trace.cpp -o test_trace && ./test_trace
// (or `make test` in this directory). Runs from the repo root or from
// cpp/ — the Tracer locates cpp/iroh_trace_rt.cpp either way.

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "iroh.hpp"

static int g_failures = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      ++g_failures;                                                     \
    }                                                                   \
  } while (0)

static std::vector<std::string> field_of(const iroh::native::NativeTrace& t,
                                         const char* event,
                                         const char* field) {
  std::vector<std::string> out;
  for (const auto& e : t.events) {
    if (e["event"].as_string() == event) {
      out.push_back(e[field].is_string() ? e[field].as_string() : std::string("<null>"));
    }
  }
  return out;
}

static std::vector<int> indents_of(const iroh::native::NativeTrace& t,
                                   const char* event) {
  std::vector<int> out;
  for (const auto& e : t.events) {
    if (e["event"].as_string() == event) {
      out.push_back(static_cast<int>(e["indent"].as_number()));
    }
  }
  return out;
}

static std::vector<std::string> skeleton(const iroh::native::NativeTrace& t) {
  std::vector<std::string> out;
  for (const auto& e : t.events) out.push_back(e["event"].as_string());
  return out;
}

static int count_event(const iroh::native::NativeTrace& t, const char* event) {
  int n = 0;
  for (const auto& e : t.events) {
    if (e["event"].as_string() == event) ++n;
  }
  return n;
}

// The pairing invariant analyze.js relies on: every FUNCTION_ENTER is
// closed by a FUNCTION_LEAVE of the same name and indent, in stack
// order, and the CALL / CALL_END depth simulation never goes negative
// and returns to zero (the invariant of the JS suite's 5000-deep test,
// at behavioural scale).
static bool pairing_holds(const iroh::native::NativeTrace& t) {
  std::vector<std::pair<std::string, int>> frames;
  int depth = 0;
  for (const auto& e : t.events) {
    const std::string& ev = e["event"].as_string();
    if (ev == "FUNCTION_CALL") {
      ++depth;
    } else if (ev == "FUNCTION_CALL_END") {
      if (--depth < 0) return false;
    } else if (ev == "FUNCTION_ENTER") {
      frames.push_back({e["name"].is_string() ? e["name"].as_string() : "",
                        static_cast<int>(e["indent"].as_number())});
    } else if (ev == "FUNCTION_LEAVE") {
      if (frames.empty()) return false;
      auto top = frames.back();
      frames.pop_back();
      if (top.first != (e["name"].is_string() ? e["name"].as_string() : "") ||
          top.second != static_cast<int>(e["indent"].as_number())) {
        return false;
      }
    }
  }
  return depth == 0 && frames.empty();
}

// Category and trigger for each native event type, exactly as the JS
// runtime emits them (src/labels.js + the JS stage patches).
static bool shape_holds(const iroh::native::NativeTrace& t) {
  for (const auto& e : t.events) {
    const std::string& ev = e["event"].as_string();
    const std::string& cat = e["category"].as_string();
    const std::string& trig = e["trigger"].as_string();
    if (ev == "FUNCTION_CALL" && !(cat == "CALL" && trig == "before")) return false;
    if (ev == "FUNCTION_ENTER" && !(cat == "FUNCTION" && trig == "enter")) return false;
    if (ev == "FUNCTION_LEAVE" && !(cat == "FUNCTION" && trig == "leave")) return false;
    if (ev == "FUNCTION_CALL_END" && !(cat == "CALL" && trig == "after")) return false;
    // Every event carries a real address, never a faked name (the JS
    // suite asserts the same format through the CLI).
    const std::string& addr = e["address"].as_string();
    if (addr.rfind("0x", 0) != 0 || addr.size() <= 2) return false;
    if (!(e["hash"].as_number() > 0)) return false;
  }
  return true;
}

// The exit-order parity rule: in every JS trace the frame-exit event
// precedes FUNCTION_CALL_END. Natively that means each CALL_END is
// immediately preceded by the matching LEAVE (same name and indent).
static bool exit_order_holds(const iroh::native::NativeTrace& t) {
  for (std::size_t i = 0; i < t.events.size(); ++i) {
    if (t.events[i]["event"].as_string() != "FUNCTION_CALL_END") continue;
    if (i == 0) return false;
    const auto& prev = t.events[i - 1];
    if (prev["event"].as_string() != "FUNCTION_LEAVE") return false;
    if (prev["name"].as_string() != t.events[i]["name"].as_string()) return false;
    if (prev["indent"].as_number() != t.events[i]["indent"].as_number()) return false;
  }
  return true;
}

int main() {
  iroh::native::Tracer tracer;

  // --- factorial: the JS suite's CPP_FACTORIAL, verbatim ------------
  {
    auto trace = tracer.trace_code(
        "#include <iostream>\n"
        "int factorial(int n) {\n"
        "  if (n == 0) return 1;\n"
        "  return n * factorial(n - 1);\n"
        "}\n"
        "int main() { std::cout << factorial(3) << std::endl; return 0; }\n");
    CHECK(trace.has_exit_code && trace.exit_code == 0);
    // The exact assertions tests/native.test.js makes through the CLI.
    CHECK((field_of(trace, "FUNCTION_CALL", "name") ==
           std::vector<std::string>{"main", "factorial(int)", "factorial(int)",
                                    "factorial(int)", "factorial(int)"}));
    CHECK((indents_of(trace, "FUNCTION_CALL") == std::vector<int>{0, 1, 2, 3, 4}));
    // Full skeleton: 5 nested calls, each CALL, ENTER ... LEAVE, END.
    CHECK((skeleton(trace) ==
           std::vector<std::string>{
               "FUNCTION_CALL", "FUNCTION_ENTER", "FUNCTION_CALL", "FUNCTION_ENTER",
               "FUNCTION_CALL", "FUNCTION_ENTER", "FUNCTION_CALL", "FUNCTION_ENTER",
               "FUNCTION_CALL", "FUNCTION_ENTER", "FUNCTION_LEAVE", "FUNCTION_CALL_END",
               "FUNCTION_LEAVE", "FUNCTION_CALL_END", "FUNCTION_LEAVE",
               "FUNCTION_CALL_END", "FUNCTION_LEAVE", "FUNCTION_CALL_END",
               "FUNCTION_LEAVE", "FUNCTION_CALL_END"}));
    CHECK(count_event(trace, "FUNCTION_RETURN") == 0);
    CHECK(shape_holds(trace));
    CHECK(pairing_holds(trace));
    CHECK(exit_order_holds(trace));
  }

  // --- void function: JS emits LEAVE, no RETURN ----------------------
  {
    auto trace = tracer.trace_code(
        "void greet() {}\n"
        "int main() { greet(); return 0; }\n");
    CHECK(trace.has_exit_code && trace.exit_code == 0);
    CHECK((field_of(trace, "FUNCTION_CALL", "name") ==
           std::vector<std::string>{"main", "greet()"}));
    CHECK((skeleton(trace) ==
           std::vector<std::string>{"FUNCTION_CALL", "FUNCTION_ENTER", "FUNCTION_CALL",
                                    "FUNCTION_ENTER", "FUNCTION_LEAVE",
                                    "FUNCTION_CALL_END", "FUNCTION_LEAVE",
                                    "FUNCTION_CALL_END"}));
    CHECK(count_event(trace, "FUNCTION_RETURN") == 0);
    CHECK(pairing_holds(trace));
    CHECK(exit_order_holds(trace));
  }

  // --- deep recursion: the JS suite's CPP_DEEP -----------------------
  {
    auto trace = tracer.trace_code(
        "int countdown(int n) {\n"
        "  if (n == 0) return 0;\n"
        "  return countdown(n - 1) + 1;\n"
        "}\n"
        "int main() { return countdown(30); }\n");
    // main returns countdown(30) == 30: the exit code is the verdict.
    CHECK(trace.has_exit_code && trace.exit_code == 30);
    CHECK(count_event(trace, "FUNCTION_CALL") == 32);
    int max_enter = -1;
    for (int i : indents_of(trace, "FUNCTION_ENTER")) {
      if (i > max_enter) max_enter = i;
    }
    // The DEEP_RECURSION evidence value the JS suite asserts.
    CHECK(max_enter == 31);
    CHECK(shape_holds(trace));
    CHECK(pairing_holds(trace));
    CHECK(exit_order_holds(trace));
  }

  // --- name resolution: static, anonymous-namespace, lambda ----------
  {
    auto trace = tracer.trace_code(
        "static int helper(int x) { return x + 1; }\n"
        "namespace { int anon_helper(int x) { return x + 2; } }\n"
        "int main() {\n"
        "  auto lam = [](int x) { return x * 2; };\n"
        "  return helper(1) + anon_helper(1) + lam(1);\n"
        "}\n");
    CHECK(trace.has_exit_code && trace.exit_code == 7);
    auto names = field_of(trace, "FUNCTION_CALL", "name");
    bool all_named = true;
    bool has_helper = false, has_anon = false, has_lambda = false;
    for (const auto& n : names) {
      if (n.empty() || n == "<null>") all_named = false;
      if (n == "helper(int)") has_helper = true;
      if (n == "(anonymous namespace)::anon_helper(int)") has_anon = true;
      if (n.find("lambda") != std::string::npos &&
          n.find("operator()") != std::string::npos) {
        has_lambda = true;
      }
    }
    CHECK(all_named);
    CHECK(has_helper);
    CHECK(has_anon);
    CHECK(has_lambda);
    CHECK(pairing_holds(trace));
  }

  // --- std:: filter: user function taking std::string is traced -----
  {
    auto trace = tracer.trace_code(
        "#include <string>\n"
        "std::string greet(std::string name) { return std::string(\"hi \") + name; }\n"
        "int main() { greet(\"x\"); return 0; }\n");
    CHECK(trace.has_exit_code && trace.exit_code == 0);
    bool has_greet = false;
    bool std_leaked = false;
    for (const auto& e : trace.events) {
      if (!e["name"].is_string()) continue;
      const std::string& n = e["name"].as_string();
      if (n.rfind("greet(", 0) == 0) has_greet = true;
      if (n.rfind("std::", 0) == 0) std_leaked = true;
    }
    CHECK(has_greet);
    CHECK(!std_leaked);
    CHECK(pairing_holds(trace));
  }

  // --- exception unwinding: hooks fire, pairing still holds ----------
  {
    auto trace = tracer.trace_code(
        "#include <stdexcept>\n"
        "int boom() { throw std::runtime_error(\"x\"); }\n"
        "int mid() { return boom(); }\n"
        "int main() {\n"
        "  try { mid(); } catch (const std::exception&) {}\n"
        "  return 0;\n"
        "}\n");
    CHECK(trace.has_exit_code && trace.exit_code == 0);
    CHECK((field_of(trace, "FUNCTION_CALL", "name") ==
           std::vector<std::string>{"main", "mid()", "boom()"}));
    // Divergence from JS, asserted as known behaviour: the thrown
    // frames still close with FUNCTION_LEAVE (see the header note).
    CHECK(count_event(trace, "FUNCTION_LEAVE") == 3);
    CHECK(pairing_holds(trace));
    CHECK(exit_order_holds(trace));
  }

  // --- category filter: the same semantics as Client::run / --events -
  {
    const char* code =
        "int factorial(int n) {\n"
        "  if (n == 0) return 1;\n"
        "  return n * factorial(n - 1);\n"
        "}\n"
        "int main() { return factorial(2); }\n";
    auto all = tracer.trace_code(code);
    auto calls_only = tracer.trace_code(code, {"CALL"});
    auto funcs_only = tracer.trace_code(code, {"FUNCTION"});
    CHECK(calls_only.events.size() == 8);   // 4 CALL + 4 CALL_END
    CHECK(funcs_only.events.size() == 8);   // 4 ENTER + 4 LEAVE
    CHECK(all.events.size() == 16);
    for (const auto& e : calls_only.events) {
      CHECK(e["category"].as_string() == "CALL");
    }
    for (const auto& e : funcs_only.events) {
      CHECK(e["category"].as_string() == "FUNCTION");
    }
    auto empty_filter = tracer.trace_code(code, {});
    CHECK(empty_filter.events.size() == all.events.size());
  }

  if (g_failures > 0) {
    std::fprintf(stderr, "test_trace: %d check(s) failed\n", g_failures);
    assert(false);
    return 1;
  }
  std::printf("test_trace: all trace-runtime checks passed\n");
  return 0;
}
