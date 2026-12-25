import re, sys

def extract_block(src, sig):
    i = src.index(sig)
    start = src.rfind("\n", 0, i) + 1
    j = src.index("{", i)
    depth = 0; k = j
    while True:
        c = src[k]
        if c == "{": depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0: break
        k += 1
    return src[start:k+1]

def extract_line(src, sig):
    i = src.index(sig)
    start = src.rfind("\n", 0, i) + 1
    end = src.index("\n", i)
    return src[start:end]

def build(src_path, class_name, methods, out_path, header_note):
    src = open(src_path, encoding="utf-8").read()
    parts = []
    for sig in ["private static final long RUN_TIMEOUT_SECONDS",
                "private static final int MAX_OUTPUT_CHARS",
                "private static final int NODE_MAX_OLD_SPACE_MB",
                "private static final Semaphore RUN_GUARD"]:
        parts.append("    " + extract_line(src, sig).strip())
    for sig in ["private static final int TREE_KILL_PASSES",
                "private static final long TREE_KILL_PASS_PAUSE_MS"]:
        if sig in src:
            parts.append("    " + extract_line(src, sig).strip())
    body = []
    for sig in methods:
        if sig not in src:
            continue
        blk = extract_block(src, sig)
        # strip the leading javadoc comment if present (keep code only, as in previous harness the blocks came with comments; keep them: they are part of verbatim)
        body.append(blk)
    code = "\n\n".join(body)
    # disclosed relaxations
    code = code.replace("private static class RunResult", "static class RunResult")
    code = code.replace("private RunResult runBounded(", "RunResult runBounded(")
    code = code.replace("private static int reflectedPid(", "static int reflectedPid(")
    out = header_note + "\npublic class " + class_name + " {\n"
    out += "\n".join(parts) + "\n\n"
    out += code + "\n}\n"
    open(out_path, "w", encoding="utf-8").write(out)
    print("generated", out_path, len(out), "bytes")

NEW_METHODS = [
    "private static class RunResult",
    "private RunResult runBounded(",
    "private RunResult runBoundedGuarded(",
    "private static void stopReader(",
    "private void killProcessTree(",
    "private static void killDeepestFirst(",
    "private static Map<Integer, long[]> scanProc(",
    "private static long[] readProcStat(",
    "private static List<int[]> descendantsOf(",
    "private static Map<Integer, Long> snapshotDescendants(",
    "private static int reflectedPid(",
    "private static void killProcess(",
    "private void readCapped(",
]
OLD_METHODS = [
    "private static class RunResult",
    "private RunResult runBounded(",
    "private RunResult runBoundedGuarded(",
    "private static void stopReader(",
    "private static void killProcess(",
    "private void readCapped(",
]

HDR = """import java.io.*;
import java.nio.charset.StandardCharsets;
import java.lang.reflect.Field;
import java.util.*;
import java.util.concurrent.Semaphore;
import java.util.concurrent.TimeUnit;
"""

base = "/home/hatch/workspace/iroh-redux-releases/_work/apk-app/"
build(base + "app/src/main/java/com/irohredux/app/MainActivity.java",
      "TreeKillExtract", NEW_METHODS, "/tmp/tkh/TreeKillExtract.java",
      HDR + "// Verbatim mechanical extraction from patched MainActivity.java (tree-kill state, 25 Dec 2026).\n// Disclosed relaxations: `private` dropped on RunResult, runBounded, reflectedPid so the driver can call them.\n")
build(base + "backups-2026-12-25-treekill/MainActivity.java",
      "OldExtract", OLD_METHODS, "/tmp/tkh/OldExtract.java",
      HDR + "// Verbatim mechanical extraction from backups-2026-12-25-treekill/MainActivity.java (pre-tree-kill state).\n// Disclosed relaxations: `private` dropped on RunResult and runBounded.\n")
