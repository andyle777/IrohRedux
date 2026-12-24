import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.*;
import java.util.concurrent.Semaphore;
import java.util.concurrent.TimeUnit;

// RunnerHarness - the patched runBounded machinery copied VERBATIM from
// MainActivity.java (server variant, 25 Dec 2026 residual-fix state) by
// mechanical extraction, with ONE disclosed shim: the `private` modifier
// on runBounded/RunResult is relaxed so the driver can call them. No
// Android references exist in the copied code (the ProcessHandle branch
// is gone), so no SDK stub is needed this time.
public class RunnerHarness {
    private static final long RUN_TIMEOUT_SECONDS = 30;
    private static final int MAX_OUTPUT_CHARS = 200_000;
    private static final int NODE_MAX_OLD_SPACE_MB = 192;
    private static final Semaphore RUN_GUARD = new Semaphore(1);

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

    RunResult runBoundedGuarded(Process p) throws InterruptedException {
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
            killProcess(p);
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

    private static void killProcess(Process p) {
        p.destroyForcibly();
    }

    private static void stopReader(Thread reader, InputStream in) {
        try {
            in.close();
        } catch (IOException ignored) {
        }
        reader.interrupt();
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
    // ---------------- driver ----------------
    static Process spawn(String... cmd) throws IOException {
        ProcessBuilder pb = new ProcessBuilder(cmd);
        pb.redirectErrorStream(true);
        return pb.start();
    }

    static void report(String name, long t0, RunResult r) {
        System.out.println(name + ": elapsed=" + (System.currentTimeMillis() - t0)
            + "ms timedOut=" + r.timedOut + " exit=" + r.exitValue
            + " outputLen=" + r.output.length());
    }

    public static void main(String[] args) throws Exception {
        RunnerHarness h = new RunnerHarness();
        String node = "/usr/bin/node";

        long t0 = System.currentTimeMillis();
        RunResult r = h.runBounded(spawn(node, "-e",
            "process.stderr.write('x'.repeat(500000)); setInterval(()=>{},1000);"));
        report("CASE1 flood", t0, r);

        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(node, "-e", "while(true){}"));
        report("CASE2 spin", t0, r);

        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(node, "-e", "process.exit(3)"));
        report("CASE3 exit3", t0, r);

        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(node, "-e", "process.stdout.write('y'.repeat(500000));"));
        report("CASE4 instant-flood", t0, r);

        // T7a: parent spawns detached child inheriting the pipe, then exits
        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(node, "-e",
            "const {spawn}=require('child_process');"
            + "spawn('/usr/bin/node',['-e','setInterval(()=>{},1000)'],{stdio:['ignore',process.stdout,process.stderr]});"
            + "console.log('parent-exiting');"));
        report("CASE5 T7a detached-child parent-exits", t0, r);

        // T7b: parent hangs; grandchild sleeps detached. Timeout path
        // kills the parent only (killProcess) - grandchild survival is
        // the named residual after the ProcessHandle correction.
        String marker = "/tmp/t7b-grandchild.txt";
        new File(marker).delete();
        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(node, "-e",
            "const {spawn}=require('child_process');"
            + "const c=spawn('/usr/bin/node',['-e','require(\\'fs\\').writeFileSync(\\'/tmp/t7b-grandchild.txt\\',String(process.pid)); setInterval(()=>{},1000)'],{stdio:'ignore',detached:true});"
            + "c.unref(); setInterval(()=>{},1000);"));
        report("CASE6 T7b hanging-parent", t0, r);
        Thread.sleep(500);
        String gpid = new String(java.nio.file.Files.readAllBytes(java.nio.file.Paths.get(marker)), StandardCharsets.UTF_8).trim();
        boolean galive = new File("/proc/" + gpid).exists();
        System.out.println("CASE6 T7b grandchild pid=" + gpid + " aliveAfterKill=" + galive
            + " (EXPECTED alive=true: tree kill does not exist on Android; named residual)");
        if (galive) Runtime.getRuntime().exec(new String[]{"kill", "-9", gpid}).waitFor();

        // FixA: two concurrent detached-child runs; guard must serialize.
        final RunResult[] res = new RunResult[2];
        final long[] done = new long[2];
        Thread[] ts = new Thread[2];
        for (int i = 0; i < 2; i++) {
            final int idx = i;
            ts[i] = new Thread(() -> {
                try {
                    Process p = spawn(node, "-e",
                        "const {spawn}=require('child_process');"
                        + "spawn('/usr/bin/node',['-e','setInterval(()=>{},1000)'],{stdio:['ignore',process.stdout,process.stderr]});"
                        + "console.log('run-parent-exiting');");
                    res[idx] = h.runBounded(p);
                    done[idx] = System.currentTimeMillis();
                } catch (Exception e) { System.out.println("CASE7 thread err: " + e); }
            });
        }
        long tA = System.currentTimeMillis();
        ts[0].start(); ts[1].start();
        Thread.sleep(1000);
        int liveReaders = 0;
        for (Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
            for (StackTraceElement el : e.getValue()) {
                if (el.getMethodName().equals("readCapped")) { liveReaders++; break; }
            }
        }
        System.out.println("CASE7 FixA liveReaderThreads@1s=" + liveReaders + " (guard bound = 1)");
        ts[0].join(); ts[1].join();
        System.out.println("CASE7 FixA bothReturned=true serializedGapMs="
            + (Math.max(done[0], done[1]) - Math.min(done[0], done[1]))
            + " totalMs=" + (System.currentTimeMillis() - tA)
            + " r0.timedOut=" + res[0].timedOut + " r1.timedOut=" + res[1].timedOut);
        System.out.println("HARNESS DONE");
    }
}
