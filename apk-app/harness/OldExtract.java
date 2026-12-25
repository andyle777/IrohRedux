import java.io.*;
import java.nio.charset.StandardCharsets;
import java.lang.reflect.Field;
import java.util.*;
import java.util.concurrent.Semaphore;
import java.util.concurrent.TimeUnit;
// Verbatim mechanical extraction from backups-2026-12-25-treekill/MainActivity.java (pre-tree-kill state).
// Disclosed relaxations: `private` dropped on RunResult and runBounded.

public class OldExtract {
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

    private RunResult runBoundedGuarded(Process p) throws InterruptedException {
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

    private static void stopReader(Thread reader, InputStream in) {
        try {
            in.close();
        } catch (IOException ignored) {
        }
        reader.interrupt();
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
