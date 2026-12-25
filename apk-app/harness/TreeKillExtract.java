import java.io.*;
import java.nio.charset.StandardCharsets;
import java.lang.reflect.Field;
import java.util.*;
import java.util.concurrent.Semaphore;
import java.util.concurrent.TimeUnit;
// Verbatim mechanical extraction from patched MainActivity.java (tree-kill state, 25 Dec 2026).
// Disclosed relaxations: `private` dropped on RunResult, runBounded, reflectedPid so the driver can call them.

public class TreeKillExtract {
    private static final long RUN_TIMEOUT_SECONDS = 30;
    private static final int MAX_OUTPUT_CHARS = 200_000;
    private static final int NODE_MAX_OLD_SPACE_MB = 192;
    private static final Semaphore RUN_GUARD = new Semaphore(1);
    private static final int TREE_KILL_PASSES = 3;
    private static final long TREE_KILL_PASS_PAUSE_MS = 50;

    static class RunResult {
        String output = "";
        boolean timedOut = false;
        int exitValue = -1;
    }

    RunResult runBounded(Process p) throws InterruptedException {
        RUN_GUARD.acquire();
        try {
            return runBoundedGuarded(p);
        } finally {
            RUN_GUARD.release();
        }
    }

    private RunResult runBoundedGuarded(Process p) throws InterruptedException {
        final Map<Integer, Long> beforeSnapshot = snapshotDescendants();
        final StringBuilder captured = new StringBuilder();
        final InputStream merged = p.getInputStream();
        Thread reader = new Thread(() -> {
            try {
                readCapped(merged, captured);
            } catch (IOException ignored) {
                // The stream dies with the process; whatever was
                // captured before that is in the buffer, or nothing.
            }
        });
        reader.setDaemon(true);
        reader.start();
        RunResult r = new RunResult();
        if (!p.waitFor(RUN_TIMEOUT_SECONDS, TimeUnit.SECONDS)) {
            killProcessTree(p, beforeSnapshot);
            r.timedOut = true;
            // Short grace for the reader to drain what the dying
            // process left in the pipe; then move on regardless.
            reader.join(2000);
            stopReader(reader, merged);
        } else {
            reader.join(2000);
            stopReader(reader, merged);
            r.exitValue = p.exitValue();
        }
        synchronized (captured) {
            r.output = captured.toString();
        }
        if (r.output.length() >= MAX_OUTPUT_CHARS) {
            r.output += "\n…output truncated at " + MAX_OUTPUT_CHARS + " chars";
        }
        return r;
    }

    private static void stopReader(Thread reader, InputStream in) {
        try {
            in.close();
        } catch (IOException ignored) {
        }
        reader.interrupt();
    }

    private void killProcessTree(Process p, Map<Integer, Long> beforeSnapshot) {
        try {
            int myPid = android.os.Process.myPid();
            int rootPid = reflectedPid(p);
            for (int pass = 0; pass < TREE_KILL_PASSES; pass++) {
                boolean lastPass = pass == TREE_KILL_PASSES - 1;
                Map<Integer, long[]> scan = scanProc();
                // Victims as {pid, depth, starttime}.
                List<long[]> victims = new ArrayList<>();
                if (rootPid > 0 && scan.containsKey(rootPid)) {
                    for (int[] v : descendantsOf(scan, rootPid)) {
                        victims.add(new long[]{v[0], v[1], scan.get(v[0])[1]});
                    }
                    if (lastPass) {
                        victims.add(new long[]{rootPid, 0, scan.get(rootPid)[1]});
                    }
                } else if (rootPid <= 0) {
                    // Fallback: diff the app's descendants
                    // against the run-start snapshot.
                    for (int[] v : descendantsOf(scan, myPid)) {
                        int pid = v[0];
                        long start = scan.get(pid)[1];
                        Long was = beforeSnapshot.get(pid);
                        if (was != null && was.longValue() == start) continue;
                        if (!lastPass && scan.get(pid)[0] == myPid) continue;
                        victims.add(new long[]{pid, v[1], start});
                    }
                }
                // rootPid > 0 but the root is already gone: its
                // children were reparented and are unwalkable
                // from here; nothing this pass can find.
                if (victims.isEmpty()) break;
                killDeepestFirst(victims, myPid);
                if (!lastPass) {
                    try {
                        Thread.sleep(TREE_KILL_PASS_PAUSE_MS);
                    } catch (InterruptedException ie) {
                        Thread.currentThread().interrupt();
                        break;
                    }
                }
            }
        } catch (Throwable ignored) {
            // Best-effort by design: degrade to the plain kill.
        }
        killProcess(p);
    }

    private static void killDeepestFirst(List<long[]> victims, int myPid) {
        int maxDepth = 0;
        for (long[] v : victims) {
            if (v[1] > maxDepth) maxDepth = (int) v[1];
        }
        for (int d = maxDepth; d >= 0; d--) {
            for (long[] v : victims) {
                if (v[1] != d) continue;
                int pid = (int) v[0];
                if (pid <= 1 || pid == myPid) continue;
                long[] now = readProcStat(pid);
                if (now == null || now[1] != v[2]) continue;
                android.os.Process.killProcess(pid);
            }
        }
    }

    private static Map<Integer, long[]> scanProc() {
        Map<Integer, long[]> out = new HashMap<>();
        File[] dirs = new File("/proc").listFiles();
        if (dirs == null) return out;
        for (File d : dirs) {
            String name = d.getName();
            if (name.isEmpty() || !Character.isDigit(name.charAt(0))) continue;
            int pid;
            try {
                pid = Integer.parseInt(name);
            } catch (NumberFormatException e) {
                continue;
            }
            long[] st = readProcStat(pid);
            if (st != null) out.put(pid, st);
        }
        return out;
    }

    private static long[] readProcStat(int pid) {
        BufferedReader r = null;
        try {
            r = new BufferedReader(new InputStreamReader(
                    new FileInputStream("/proc/" + pid + "/stat"),
                    StandardCharsets.UTF_8));
            String line = r.readLine();
            if (line == null) return null;
            int close = line.lastIndexOf(')');
            if (close < 0) return null;
            String[] f = line.substring(close + 2).split(" ");
            // f[0] = field 3 (state), f[1] = field 4 (ppid),
            // f[19] = field 22 (starttime).
            if (f.length < 20) return null;
            return new long[]{Long.parseLong(f[1]), Long.parseLong(f[19])};
        } catch (Throwable t) {
            return null;
        } finally {
            if (r != null) {
                try {
                    r.close();
                } catch (IOException ignored) {
                }
            }
        }
    }

    private static List<int[]> descendantsOf(Map<Integer, long[]> scan, int root) {
        Map<Integer, List<Integer>> children = new HashMap<>();
        for (Map.Entry<Integer, long[]> e : scan.entrySet()) {
            int ppid = (int) e.getValue()[0];
            List<Integer> kids = children.get(ppid);
            if (kids == null) {
                kids = new ArrayList<>();
                children.put(ppid, kids);
            }
            kids.add(e.getKey());
        }
        List<int[]> out = new ArrayList<>();
        Set<Integer> seen = new HashSet<>();
        List<Integer> frontier = new ArrayList<>();
        frontier.add(root);
        seen.add(root);
        int depth = 0;
        while (!frontier.isEmpty()) {
            depth++;
            List<Integer> next = new ArrayList<>();
            for (int parent : frontier) {
                List<Integer> kids = children.get(parent);
                if (kids == null) continue;
                for (int kid : kids) {
                    if (!seen.add(kid)) continue;
                    out.add(new int[]{kid, depth});
                    next.add(kid);
                }
            }
            frontier = next;
        }
        return out;
    }

    private static Map<Integer, Long> snapshotDescendants() {
        Map<Integer, Long> out = new HashMap<>();
        try {
            Map<Integer, long[]> scan = scanProc();
            int myPid = android.os.Process.myPid();
            for (int[] v : descendantsOf(scan, myPid)) {
                out.put(v[0], scan.get(v[0])[1]);
            }
        } catch (Throwable ignored) {
        }
        return out;
    }

    static int reflectedPid(Process p) {
        try {
            Class<?> c = p.getClass();
            while (c != null) {
                try {
                    Field f = c.getDeclaredField("pid");
                    f.setAccessible(true);
                    return f.getInt(p);
                } catch (NoSuchFieldException e) {
                    c = c.getSuperclass();
                }
            }
        } catch (Throwable ignored) {
        }
        return -1;
    }

    private static void killProcess(Process p) {
        p.destroyForcibly();
    }

    private void readCapped(InputStream in, StringBuilder sb) throws IOException {
        try (BufferedReader r = new BufferedReader(
                new InputStreamReader(in, StandardCharsets.UTF_8))) {
            char[] buf = new char[8192];
            int n;
            while ((n = r.read(buf)) != -1) {
                synchronized (sb) {
                    if (sb.length() < MAX_OUTPUT_CHARS) {
                        sb.append(buf, 0, Math.min(n, MAX_OUTPUT_CHARS - sb.length()));
                    }
                }
            }
        }
    }
}
