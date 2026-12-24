package com.irohredux.app;

import android.app.Activity;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.os.Build;
import android.os.Bundle;
import android.widget.Button;
import android.widget.EditText;
import android.widget.TextView;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.Semaphore;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * IrohRedux on Android: a minimal terminal-style front end for the Iroh CLI.
 *
 * The APK embeds a Node.js runtime (Termux build, arm64) as a native
 * library (lib/arm64-v8a/libnode.so) plus the IrohRedux engine
 * (cli/ + dist/ + python/ + cpp/ + irohscript/). On first launch the
 * engine payload is copied to the app's files directory; the Node
 * binary is NOT copied — the platform extracts it into
 * nativeLibraryDir, which is the one directory an app targeting API
 * 29+ is allowed to execute from (Fix Spec 2.6: the old assets/node
 * copy into files/bin/ could never run, error=13). Runs are the CLI
 * itself: node cli/iroh.js program.js [--analyze|--scan|--live|
 * --direct|--translate python], with a 30 s cap (the CLI has no timeout
 * of its own, so the app imposes one).
 *
 * Works offline — no network required: the manifest requests no
 * permissions, the Java source opens no socket, and the engine never
 * fetches anything. Everything the app runs is inside the APK.
 *
 * The phone is also a local server: after setup succeeds the app
 * starts `node cli/iroh.js serve` (port 8471, local network only)
 * and shows the address on the status line. A laptop on the same
 * Wi-Fi runs `iroh node --server <phone-ip>:8471` and supplies the
 * legs the phone cannot run (Python, C++, IrohScript, BASIC). The
 * server is best-effort: if it fails to start, the status line says
 * so and the local JS legs keep working. Serving is local-network
 * only — no internet is needed, and the server never calls out.
 *
 * Limits, stated honestly: there is no python3 on Android, so the
 * Python, C++, IrohScript and BASIC legs cannot run inside the APK —
 * the JavaScript legs (trace / analyze / scan / live / direct /
 * translate to Python) are the working core. The Python and IrohScript
 * sources still ship in the APK as reference material.
 */
public class MainActivity extends Activity {

    private static final long RUN_TIMEOUT_SECONDS = 30;
    private static final int MAX_OUTPUT_CHARS = 200_000;
    // Hardening step 3 (Aether brief W5): the child's V8 heap is
    // bounded, so a pasted program that allocates hard dies with a
    // heap error instead of taking the app (and the device) with it.
    // Naming, corrected 25 Dec (Aether residual 3): this number is
    // the V8 OLD-SPACE HEAP cap only — it is NOT a bound on the
    // child's total memory. Process RSS runs higher (the node
    // binary itself, the other heap spaces, native memory): a
    // runaway allocation measured ~197 MB peak RSS on the desktop
    // harness against this 192 MB old-space cap. Any memory figure
    // quoted for a run must be published as measured process RSS,
    // never as this constant.
    private static final int NODE_MAX_OLD_SPACE_MB = 192;

    // Residual fix A (25 Dec, Aether residual 1): bounded runs are
    // serialized — at most one runBounded is live at a time, so
    // detached-grandchild runs cannot accumulate parked reader
    // threads and 200k capture buffers without limit; a second
    // run waits on this guard until the first finishes. Named
    // residual that remains: a finished run's reader thread can
    // still stay parked until the last writer on its pipe exits
    // (closing the stream does not wake a blocked pipe read on
    // the desktop JVM, and ART is untested); it is a daemon
    // holding only its capped buffer, and the guard bounds LIVE
    // runs to one.
    private static final Semaphore RUN_GUARD = new Semaphore(1);

    private static final String[] EXAMPLES = {
            // 1. Factorial — plain trace.
            "function factorial(n) {\n"
                    + "  if (n <= 1) return 1;\n"
                    + "  return n * factorial(n - 1);\n"
                    + "}\n"
                    + "console.log(factorial(5));\n",
            // 2. Hot loop — the AI analysis should flag HOT_LOOP.
            "let total = 0;\n"
                    + "for (let i = 0; i < 150; i++) {\n"
                    + "  total += i;\n"
                    + "}\n"
                    + "console.log(total);\n",
            // 3. One-sided branch — the synthesiser target in 1.1.0.
            "function grade(score) {\n"
                    + "  if (score > 10) return 'pass';\n"
                    + "  return 'fail';\n"
                    + "}\n"
                    + "console.log(grade(5));\n"
    };

    private TextView statusView;
    private TextView outputView;
    private EditText codeView;
    private File nodeBin;
    private File irohDir;
    private volatile boolean ready = false;
    private int exampleIndex = 0;
    // Hardening step 1 (Aether brief W1): each run's program file
    // gets its own name under filesDir/programs/ — never a fixed
    // name, and never inside the runtime tree it executes from.
    private final AtomicInteger runCounter = new AtomicInteger();

    // Local server (see SERVER.md in the repo): the phone serves
    // the engine over the local network, and laptop nodes supply
    // the legs Android cannot run. Best-effort — the app works
    // without it.
    private static final int SERVER_PORT = 8471;
    private static final long SERVER_START_TIMEOUT_MS = 15000;
    private Process serverProcess;
    private volatile String baseStatus = "";
    private volatile String serverStatus = "";

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        statusView = findViewById(R.id.status);
        outputView = findViewById(R.id.output);
        codeView = findViewById(R.id.code);
        codeView.setText(EXAMPLES[0]);

        nodeBin = new File(getApplicationInfo().nativeLibraryDir, "libnode.so");
        irohDir = new File(getFilesDir(), "iroh");

        findViewById(R.id.btn_trace).setOnClickListener(v -> runCli(new String[0]));
        findViewById(R.id.btn_analyze).setOnClickListener(v -> runCli(new String[]{"--analyze"}));
        findViewById(R.id.btn_scan).setOnClickListener(v -> runCli(new String[]{"--scan"}));
        findViewById(R.id.btn_live).setOnClickListener(v -> runCli(new String[]{"--live"}));
        findViewById(R.id.btn_direct).setOnClickListener(v -> runCli(new String[]{"--direct"}));
        findViewById(R.id.btn_translate).setOnClickListener(v -> runCli(new String[]{"--translate", "python"}));
        findViewById(R.id.btn_example).setOnClickListener(v -> {
            exampleIndex = (exampleIndex + 1) % EXAMPLES.length;
            codeView.setText(EXAMPLES[exampleIndex]);
            outputView.setText("");
        });
        findViewById(R.id.btn_clear).setOnClickListener(v -> outputView.setText(""));

        setButtonsEnabled(false);
        new Thread(this::setup).start();
    }

    private void setButtonsEnabled(boolean enabled) {
        runOnUiThread(() -> {
            for (int id : new int[]{R.id.btn_trace, R.id.btn_analyze, R.id.btn_scan,
                    R.id.btn_live, R.id.btn_direct, R.id.btn_translate}) {
                Button b = findViewById(id);
                if (b != null) b.setEnabled(enabled);
            }
        });
    }

    private void setStatus(final String text) {
        runOnUiThread(() -> statusView.setText(text));
    }

    // The status line is two parts: the base (set once by setup())
    // and the server suffix (set by the server thread). Either part
    // changing re-renders the whole line.
    private void updateStatus() {
        setStatus(baseStatus + serverStatus);
    }

    private void setOutput(final String text) {
        runOnUiThread(() -> outputView.setText(text));
    }

    /** First-run setup: unpack the engine payload. The Node binary
     * is NOT copied or chmodded here: the platform extracted
     * libnode.so into nativeLibraryDir at install time, and it is
     * already executable (Fix Spec 2.6). */
    private void setup() {
        try {
            String version = "unknown";
            try {
                version = getPackageManager()
                        .getPackageInfo(getPackageName(), 0).versionName;
            } catch (PackageManager.NameNotFoundException ignored) {
            }
            File marker = new File(getFilesDir(), "setup-version.txt");
            boolean alreadyDone = false;
            if (marker.exists()) {
                try {
                    String done = new String(
                            java.nio.file.Files.readAllBytes(marker.toPath()),
                            StandardCharsets.UTF_8).trim();
                    alreadyDone = done.equals(version) && nodeBin.canExecute()
                            && new File(irohDir, "cli/iroh.js").exists();
                } catch (IOException ignored) {
                }
            }
            if (!alreadyDone) {
                if (!nodeBin.exists()) {
                    throw new IOException("libnode.so missing from nativeLibraryDir: " + nodeBin);
                }
                setStatus("Setting up the engine payload (first run)…");
                copyAssetDir("iroh", irohDir);
                try (OutputStream out = new FileOutputStream(marker)) {
                    out.write(version.getBytes(StandardCharsets.UTF_8));
                }
            }
            String nodeVersion = runSimple(
                    new String[]{nodeBin.getAbsolutePath(), "--version"}, irohDir);
            ready = true;
            baseStatus = "Ready — Node " + nodeVersion.trim()
                    + " · IrohRedux " + version
                    + " · JS legs only (no python3 on Android)";
            updateStatus();
            setButtonsEnabled(true);
            // The phone becomes a local server (best-effort): a
            // laptop node on the same Wi-Fi supplies the legs
            // Android cannot run. If the server fails to start, the
            // status line says so and the local legs keep working.
            new Thread(this::startServer).start();
        } catch (Exception e) {
            setStatus("Setup failed: " + e.getMessage());
        }
    }

    /** Start `iroh serve` in the background and show its address on
     * the status line. Reads the server's one stdout JSON line
     * ({"type":"listening","port":8471,"addresses":[...]}) and takes
     * the first non-loopback address. If no listening line arrives
     * within 15 s, or the process dies, the server is marked
     * unavailable and the app keeps working locally. */
    private void startServer() {
        try {
            List<String> cmd = new ArrayList<>();
            cmd.add(nodeBin.getAbsolutePath());
            cmd.add(new File(irohDir, "cli/iroh.js").getAbsolutePath());
            cmd.add("serve");
            cmd.add("--port");
            cmd.add(String.valueOf(SERVER_PORT));
            ProcessBuilder pb = new ProcessBuilder(cmd);
            pb.directory(irohDir);
            pb.redirectInput(ProcessBuilder.Redirect.PIPE);
            String nativeLibDir = getApplicationInfo().nativeLibraryDir;
            String ld = pb.environment().get("LD_LIBRARY_PATH");
            pb.environment().put("LD_LIBRARY_PATH",
                    nativeLibDir + (ld == null ? "" : ":" + ld));
            pb.environment().put("HOME", getFilesDir().getAbsolutePath());
            pb.environment().put("TMPDIR", getCacheDir().getAbsolutePath());
            File irohscript = new File(irohDir, "irohscript");
            if (irohscript.isDirectory()) {
                pb.environment().put("IROHSCRIPT_HOME",
                        irohscript.getAbsolutePath());
            }
            serverProcess = pb.start();
            serverProcess.getOutputStream().close();
            // Drain stderr on a thread of its own: the server logs
            // one line per request there, and an undrained pipe
            // would eventually block it.
            new Thread(() -> {
                try {
                    byte[] buf = new byte[8192];
                    InputStream err = serverProcess.getErrorStream();
                    while (err.read(buf) != -1) {
                        // Discard.
                    }
                } catch (IOException ignored) {
                }
            }).start();
            BufferedReader r = new BufferedReader(new InputStreamReader(
                    serverProcess.getInputStream(), StandardCharsets.UTF_8));
            long deadline = System.currentTimeMillis() + SERVER_START_TIMEOUT_MS;
            boolean found = false;
            while (System.currentTimeMillis() < deadline) {
                if (!processAlive(serverProcess)) break;
                if (r.ready()) {
                    String line = r.readLine();
                    if (line == null) break; // process died
                    if (line.contains("\"listening\"")) {
                        try {
                            JSONObject obj = new JSONObject(line);
                            int port = obj.getInt("port");
                            JSONArray addresses = obj.getJSONArray("addresses");
                            String shown = null;
                            for (int i = 0; i < addresses.length(); i++) {
                                String a = addresses.getString(i);
                                if (!a.equals("127.0.0.1")) {
                                    shown = a;
                                    break;
                                }
                            }
                            if (shown == null && addresses.length() > 0) {
                                shown = addresses.getString(0);
                            }
                            if (shown != null) {
                                serverStatus = " · Server on " + shown + ":" + port;
                                updateStatus();
                                found = true;
                            }
                        } catch (Exception ignored) {
                            // A malformed listening line is not fatal;
                            // keep waiting for a good one.
                        }
                        if (found) break;
                    }
                } else {
                    try {
                        Thread.sleep(100);
                    } catch (InterruptedException ignored) {
                        break;
                    }
                }
            }
            if (!found) {
                try {
                    serverProcess.destroyForcibly();
                } catch (Exception ignored) {
                }
                serverStatus = " · Server unavailable (local legs still work)";
                updateStatus();
                return;
            }
            // The server prints nothing else on stdout; drain until
            // it dies, then say so.
            while (r.readLine() != null) {
                // Discard.
            }
            serverStatus = " · Server stopped (local legs still work)";
            updateStatus();
        } catch (Exception e) {
            serverStatus = " · Server unavailable (local legs still work)";
            updateStatus();
        }
    }

    // Process.isAlive() needs API 26; exitValue() works on API 24
    // (this app's minSdk) with IllegalThreadStateException while
    // the process is still running.
    private static boolean processAlive(Process p) {
        try {
            p.exitValue();
            return false;
        } catch (IllegalThreadStateException e) {
            return true;
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        if (serverProcess != null) {
            try {
                serverProcess.destroy();
            } catch (Exception ignored) {
            }
        }
    }

    private void runCli(String[] flags) {
        if (!ready) {
            setOutput("Still setting up — try again in a moment.");
            return;
        }
        final String code = codeView.getText().toString();
        setOutput("Running…");
        new Thread(() -> {
            try {
                // Hardening step 1 (Aether brief W1): the editor text
                // is written OUTSIDE the runtime tree — to
                // filesDir/programs/program-<n>.js — not to
                // filesDir/iroh/program.js, where it lived inside the
                // directory it executes from, as the app's uid.
                File programsDir = new File(getFilesDir(), "programs");
                if (!programsDir.isDirectory() && !programsDir.mkdirs()) {
                    throw new IOException("cannot create " + programsDir);
                }
                File program = new File(programsDir,
                        "program-" + runCounter.incrementAndGet() + ".js");
                try (OutputStream out = new FileOutputStream(program)) {
                    out.write(code.getBytes(StandardCharsets.UTF_8));
                }
                // Fix 3 (24 Dec): programs/ otherwise grows by one
                // file per run, forever — nothing ever deleted them.
                // Drop earlier runs' files, keeping only the one
                // about to execute. Deleting a still-running earlier
                // program's file is safe on Linux/Android: node holds
                // it open, and unlink keeps the inode alive until the
                // last fd closes. The engine's trace temps
                // (.iroh-trace-*.mjs, written beside the program)
                // get the same treatment.
                File[] stale = programsDir.listFiles();
                if (stale != null) {
                    for (File f : stale) {
                        String name = f.getName();
                        if (!f.equals(program) && f.isFile()
                                && (name.startsWith("program-")
                                    || name.startsWith(".iroh-trace-"))) {
                            f.delete();
                        }
                    }
                }
                List<String> cmd = new ArrayList<>();
                cmd.add(nodeBin.getAbsolutePath());
                cmd.add("--max-old-space-size=" + NODE_MAX_OLD_SPACE_MB);
                cmd.add(new File(irohDir, "cli/iroh.js").getAbsolutePath());
                cmd.add(program.getAbsolutePath());
                for (String f : flags) cmd.add(f);
                ProcessBuilder pb = new ProcessBuilder(cmd);
                pb.directory(irohDir);
                pb.redirectInput(ProcessBuilder.Redirect.PIPE);
                String nativeLibDir = getApplicationInfo().nativeLibraryDir;
                String ld = pb.environment().get("LD_LIBRARY_PATH");
                pb.environment().put("LD_LIBRARY_PATH",
                        nativeLibDir + (ld == null ? "" : ":" + ld));
                pb.environment().put("HOME", getFilesDir().getAbsolutePath());
                pb.environment().put("TMPDIR", getCacheDir().getAbsolutePath());
                File irohscript = new File(irohDir, "irohscript");
                if (irohscript.isDirectory()) {
                    pb.environment().put("IROHSCRIPT_HOME",
                            irohscript.getAbsolutePath());
                }
                // Hardening step 2 (Aether brief W4): stderr is
                // merged into the one stream runBounded drains, so
                // no pipe can fill unread while the deadline waits.
                pb.redirectErrorStream(true);
                Process p = pb.start();
                p.getOutputStream().close();
                RunResult r = runBounded(p);
                if (r.timedOut) {
                    setOutput("Timed out after " + RUN_TIMEOUT_SECONDS
                            + " s (the CLI has no timeout of its own). "
                            + "Partial output:\n" + r.output);
                    return;
                }
                StringBuilder sb = new StringBuilder();
                sb.append("exit ").append(r.exitValue).append("\n");
                if (!r.output.isEmpty()) sb.append(r.output);
                setOutput(sb.toString());
            } catch (Exception e) {
                setOutput("Run failed: " + e);
            }
        }).start();
    }

    /** Runs a short command and returns its output, for the setup probe. */
    private String runSimple(String[] cmd, File cwd) throws IOException, InterruptedException {
        // Hardening step 3: the memory bound is the second argv
        // element here too, not just on editor runs.
        List<String> full = new ArrayList<>();
        full.add(cmd[0]);
        full.add("--max-old-space-size=" + NODE_MAX_OLD_SPACE_MB);
        for (int i = 1; i < cmd.length; i++) full.add(cmd[i]);
        ProcessBuilder pb = new ProcessBuilder(full);
        pb.directory(cwd);
        pb.redirectInput(ProcessBuilder.Redirect.PIPE);
        String nativeLibDir = getApplicationInfo().nativeLibraryDir;
        String ld = pb.environment().get("LD_LIBRARY_PATH");
        pb.environment().put("LD_LIBRARY_PATH",
                nativeLibDir + (ld == null ? "" : ":" + ld));
        pb.environment().put("HOME", getFilesDir().getAbsolutePath());
        pb.environment().put("TMPDIR", getCacheDir().getAbsolutePath());
        // Hardening step 2: one merged stream, the shared deadline.
        pb.redirectErrorStream(true);
        Process p = pb.start();
        p.getOutputStream().close();
        RunResult r = runBounded(p);
        if (r.timedOut) {
            throw new IOException("node --version timed out after "
                    + RUN_TIMEOUT_SECONDS + " s");
        }
        if (r.exitValue != 0) {
            throw new IOException("node --version exited " + r.exitValue + ": " + r.output);
        }
        return r.output;
    }

    /** Outcome of a bounded process run (hardening step 2). */
    private static class RunResult {
        String output = "";
        boolean timedOut = false;
        int exitValue = -1;
    }

    /** Drains p's single (merged) stream on a reader thread while
     * the deadline runs around the WHOLE run (hardening step 2,
     * Aether brief W4). The old order — read stdout to EOF, then
     * stderr to EOF, then waitFor — meant a program that filled the
     * 64 KiB stderr pipe while holding stdout open blocked the
     * reader forever: waitFor was never reached, destroyForcibly
     * never ran, and only force-stop recovered. One stream, one
     * constant (RUN_TIMEOUT_SECONDS), one timeout message shape in
     * both run methods.
     *
     * Fix 1 (24 Dec): the drain after a NORMAL exit is bounded by
     * the same 2 s grace as the timeout path. A detached child that
     * inherited the merged pipe can hold it open after the parent
     * exits, so EOF may never arrive; the unbounded join() hung the
     * run on "Running…" forever and leaked the reader thread. The
     * reader now fills a shared buffer as it goes, so whatever was
     * captured by the end of the grace is the output, and the
     * reader is stopped (stream closed, thread interrupted, daemon)
     * rather than left parked on the pipe.
     *
     * Residual fix A (25 Dec): runs are serialized through
     * RUN_GUARD (see the field's comment) — this method is the
     * guard; the work happens in runBoundedGuarded. */
    private RunResult runBounded(Process p) throws InterruptedException {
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

    /** Best-effort stop for a reader that outlived its grace: close
     * the stream (which fails the blocked read) and interrupt; the
     * thread is a daemon, so even a read that never wakes cannot
     * hold the app open. */
    private static void stopReader(Thread reader, InputStream in) {
        try {
            in.close();
        } catch (IOException ignored) {
        }
        reader.interrupt();
    }

    /** Kills p on the timeout path. destroyForcibly() kills only
     * the node pid itself; any children the program spawned
     * survive the timeout — a known residual limit, stated rather
     * than hidden.
     *
     * History, corrected 25 Dec (Aether residual 2): fix 2
     * (24 Dec) tried to walk the tree with java.lang.ProcessHandle
     * (p.toHandle().descendants()), gated on API 26+. That API
     * does not exist on Android at ANY level: ProcessHandle is
     * absent from the android-34 stub jar (the jar's
     * java/lang/Process has no pid() and no toHandle(), and there
     * is no ProcessHandle class in the jar at all) and has zero
     * entries in the SDK's own API database
     * (platforms/android-34/data/api-versions.xml) — the database
     * lint's NewApi check is built from. The code compiled only
     * because desktop javac resolved ProcessHandle from the JDK's
     * own java.base, and the desktop harness exercised it on the
     * JVM, where the API exists. On a real device the branch
     * would have thrown NoSuchMethodError — an Error, which the
     * old catch (Exception) would NOT have caught — the first
     * time a program timed out on API 26+, crashing the run
     * instead of killing anything. The branch is removed: there
     * is no API level to gate it on. A real tree kill on Android
     * would need a /proc walk, which is a separate change.
     * (Process groups are not an option either: the child shares
     * the app's own process group, so a group kill would kill
     * the app.) */
    private static void killProcess(Process p) {
        p.destroyForcibly();
    }

    /** Reads `in` into `sb` until EOF, appending incrementally
     * (under sb's monitor) and never growing sb past
     * MAX_OUTPUT_CHARS — excess is drained and dropped so the
     * writer never blocks on a full pipe. Incremental appends are
     * what let runBounded keep partial output when the drain has
     * to be cut off (fix 1). The truncation marker is added by
     * runBounded once the final length is known. */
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

    private void copyAssetFile(String asset, File dest) throws IOException {
        dest.getParentFile().mkdirs();
        AssetManager am = getAssets();
        try (InputStream in = am.open(asset);
             OutputStream out = new FileOutputStream(dest)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
        }
    }

    private void copyAssetDir(String assetDir, File destDir) throws IOException {
        AssetManager am = getAssets();
        String[] names = am.list(assetDir);
        if (names == null) return;
        if (names.length == 0) {
            // It is a file, not a directory.
            copyAssetFile(assetDir, destDir);
            return;
        }
        destDir.mkdirs();
        for (String name : names) {
            copyAssetDir(assetDir + "/" + name, new File(destDir, name));
        }
    }
}
