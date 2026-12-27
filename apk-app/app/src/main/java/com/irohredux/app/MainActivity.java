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

import java.lang.reflect.Field;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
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
 * Works offline — no network required for the local legs: the
 * Java source opens no socket itself and the engine never fetches
 * anything. Everything the app runs is inside the APK. The
 * manifest declares exactly one permission, INTERNET (the ruled
 * sequence's final step, 27 Dec 2026): Android requires it for
 * any socket use, and the serve child below binds one.
 *
 * The phone is also a local server: after setup succeeds the app
 * starts `node cli/iroh.js serve` (port 8471, bound to 0.0.0.0
 * with a per-install token of 64 hex chars, generated on first
 * launch and kept in the app's private files; serve refuses a
 * non-loopback bind without a token of at least 32 chars) and
 * shows the address and token on the status line. A laptop on
 * the same Wi-Fi runs `iroh node --server <phone-ip>:8471
 * --token <token>` and supplies the legs the phone cannot run
 * (Python, C++, IrohScript, BASIC). The server is best-effort:
 * if it fails to start, the status line says so and the local JS
 * legs keep working. Serving is local-network only — no internet
 * is needed, and the server never calls out.
 *
 * Limits, stated honestly: there is no python3 on Android, so the
 * Python, C++, IrohScript and BASIC legs cannot run inside the APK —
 * the JavaScript legs (trace / analyze / scan / live / direct /
 * translate to Python) are the working core. The Python and IrohScript
 * sources still ship in the APK as reference material.
 *
 * Hardening step 4 (26 Dec 2026, Aether brief W1): the extracted
 * payload tree is verified on every launch against a build-time
 * SHA-256 manifest (assets/payload-manifest.sha256, generated over
 * assets/iroh/ by gen_payload_manifest.py during the build) and
 * setup fails closed on any missing, altered or extra file — see
 * verifyPayloadTree below. setup-version.txt is a cache hint for
 * skipping the copy only; it is not an integrity check. Step 6:
 * the manifest sets allowBackup=false and runs this activity in
 * its own :payload process, and every spawned child already gets
 * HOME pinned to the private files dir (the step-2/3 environment
 * code). INTERNET landed as the ruled sequence's final step on
 * 27 Dec 2026 (see the manifest); it is the only permission the
 * app declares.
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
    // residual that remains: on the TIMEOUT path the tree
    // kill (see killProcessTree) now kills the pipe's writers,
    // so the reader sees EOF and frees itself. On a NORMAL exit
    // with a detached child still holding the pipe, the writers
    // cannot be walked — the parent is dead and its children
    // have been reparented away — so that run's reader can
    // still stay parked until the last writer exits on its own;
    // it is a daemon holding only its capped buffer, and the
    // guard bounds LIVE runs to one.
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
            boolean upgrade = false;
            if (marker.exists()) {
                try {
                    String done = new String(readAllBytes(marker),
                            StandardCharsets.UTF_8).trim();
                    alreadyDone = done.equals(version) && nodeBin.canExecute()
                            && new File(irohDir, "cli/iroh.js").exists();
                    upgrade = !done.isEmpty() && !done.equals(version);
                } catch (IOException ignored) {
                }
            }
            if (!alreadyDone) {
                if (upgrade) {
                    // Upgrade path (audit AND-03): a plain overlay
                    // copy would leave files the new payload
                    // removed or renamed behind as extras, and the
                    // step-4 gate would then fail the first launch
                    // with no recovery offered (alreadyDone is
                    // false on this path). Wipe first, copy
                    // pristine.
                    deleteRecursively(irohDir);
                }
                if (!nodeBin.exists()) {
                    throw new IOException("libnode.so missing from nativeLibraryDir: " + nodeBin);
                }
                setStatus("Setting up the engine payload (first run)…");
                copyAssetDir("iroh", irohDir);
                try (OutputStream out = new FileOutputStream(marker)) {
                    out.write(version.getBytes(StandardCharsets.UTF_8));
                }
            }
            // Hardening step 4 (Aether brief W1): the payload
            // tree is verified against the build-time hash
            // manifest on EVERY launch, before anything executes
            // from it — the marker above is now only a cache hint
            // for skipping the copy, never an integrity check
            // (anything that can write the tree can rewrite the
            // marker; the manifest lives inside the signed APK).
            // Fail closed: a tree that does not match its
            // manifest exactly — a missing, altered or extra
            // file — is never run from. One recovery is allowed
            // when the CACHED tree fails (a fresh copy that fails
            // means the APK itself is inconsistent, and there is
            // nothing sound to recover to): wipe the tree,
            // restore the pristine bytes from the APK, and
            // verify again. If the restored tree still fails,
            // setup aborts and the app stays not-ready.
            String integrityProblem = verifyPayloadTree();
            if (integrityProblem != null && alreadyDone) {
                setStatus("Payload failed its integrity check — restoring it from the APK…");
                deleteRecursively(irohDir);
                copyAssetDir("iroh", irohDir);
                try (OutputStream out = new FileOutputStream(marker)) {
                    out.write(version.getBytes(StandardCharsets.UTF_8));
                }
                integrityProblem = verifyPayloadTree();
            }
            if (integrityProblem != null) {
                throw new IOException("payload integrity check failed: "
                        + integrityProblem);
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

    // ---- Hardening step 4 (Aether brief W1): payload hash gate ----

    private static final String PAYLOAD_MANIFEST_ASSET = "payload-manifest.sha256";

    /** Verifies the extracted payload tree (filesDir/iroh)
     * against the build-time manifest. Returns null on a pass,
     * otherwise a short description of the problem. A manifest
     * that cannot even be read is a failure, not a skip: an
     * unverifiable payload is an untrusted payload. */
    private String verifyPayloadTree() {
        Map<String, String> manifest;
        try (InputStream in = getAssets().open(PAYLOAD_MANIFEST_ASSET)) {
            manifest = parsePayloadManifest(in);
        } catch (IOException e) {
            return "payload manifest unreadable: " + e.getMessage();
        }
        return verifyPayload(manifest, irohDir);
    }

    /** Parses the manifest's sha256sum-shaped lines
     * ("<hex> <relative/path>", forward slashes); '#' comments
     * and blank lines are skipped. Strict (audit AND-06): any
     * other line shape is a hard failure, not a silent skip — a
     * dropped entry plus its absent file would otherwise pass
     * the gate together. The hex must be exactly 64 lowercase
     * hex chars, a path may not repeat, and when the header
     * carries "# files: N" the parsed count must equal it.
     * Static and Android-free so the desktop harness can
     * exercise it verbatim (see harness/GateCheck.java). */
    private static Map<String, String> parsePayloadManifest(InputStream in)
            throws IOException {
        Map<String, String> out = new HashMap<>();
        BufferedReader r = new BufferedReader(
                new InputStreamReader(in, StandardCharsets.UTF_8));
        String line;
        int declared = -1;
        while ((line = r.readLine()) != null) {
            line = line.trim();
            if (line.isEmpty()) continue;
            if (line.startsWith("#")) {
                if (line.startsWith("# files:")) {
                    try {
                        declared = Integer.parseInt(
                                line.substring("# files:".length()).trim());
                    } catch (NumberFormatException e) {
                        throw new IOException(
                                "malformed payload manifest count line: " + line);
                    }
                }
                continue;
            }
            int sp = line.indexOf(' ');
            String hex = sp > 0 ? line.substring(0, sp) : "";
            String path = sp > 0 ? line.substring(sp + 1).trim() : "";
            if (hex.length() != 64 || path.isEmpty()) {
                throw new IOException("malformed payload manifest line: " + line);
            }
            for (int i = 0; i < hex.length(); i++) {
                char c = hex.charAt(i);
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
                    throw new IOException(
                            "malformed payload manifest hash: " + line);
                }
            }
            if (out.put(path, hex) != null) {
                throw new IOException(
                        "duplicate payload manifest path: " + path);
            }
        }
        if (declared >= 0 && declared != out.size()) {
            throw new IOException("payload manifest declares " + declared
                    + " files but lists " + out.size());
        }
        return out;
    }

    /** The gate itself: the tree under root must contain
     * exactly the manifest's files, each with its manifest
     * SHA-256. Returns null when the tree passes, otherwise the
     * first problem found (entries are checked in sorted order
     * so the report is deterministic). Static and Android-free
     * — harness/GateCheck.java runs this verbatim against the
     * real payload on the desktop. */
    private static String verifyPayload(Map<String, String> manifest, File root) {
        if (manifest.isEmpty()) return "payload manifest is empty";
        if (!root.isDirectory()) return "payload tree missing: " + root;
        Map<String, File> actual = new HashMap<>();
        Set<String> ancestors = new HashSet<>();
        try {
            ancestors.add(root.getCanonicalPath());
        } catch (IOException e) {
            return "payload tree unreadable: " + root;
        }
        collectPayloadFiles(root, "", actual, ancestors);
        List<String> expected = new ArrayList<>(manifest.keySet());
        Collections.sort(expected);
        for (String rel : expected) {
            File f = actual.get(rel);
            if (f == null) return "payload file missing: " + rel;
            if (!f.isFile()) {
                return "payload entry is not a regular file: " + rel;
            }
            String got;
            try {
                got = sha256Hex(f);
            } catch (IOException e) {
                return "payload file unreadable: " + rel
                        + " (" + e.getMessage() + ")";
            }
            if (!got.equals(manifest.get(rel))) {
                return "payload file failed its hash check: " + rel;
            }
        }
        List<String> present = new ArrayList<>(actual.keySet());
        Collections.sort(present);
        for (String rel : present) {
            if (!manifest.containsKey(rel)) {
                return "unexpected file in the payload tree: " + rel;
            }
        }
        return null;
    }

    /** Records every entry under dir as "relative/path" -> file,
     * with forward slashes, matching the manifest's paths.
     * Symlink discipline (audit AND-05): a directory whose
     * canonical path is already an ancestor is a cycle — it is
     * recorded as a single entry (which then fails the regular-
     * file check in verifyPayload) instead of recursing forever;
     * non-regular entries (FIFOs, sockets, devices) are recorded
     * too, so the gate sees them as extras or non-regular files
     * rather than not seeing them at all. */
    private static void collectPayloadFiles(File dir, String prefix,
                                            Map<String, File> out, Set<String> ancestors) {
        File[] kids = dir.listFiles();
        if (kids == null) return;
        for (File k : kids) {
            String rel = prefix.isEmpty() ? k.getName() : prefix + "/" + k.getName();
            if (k.isDirectory()) {
                String canon;
                try {
                    canon = k.getCanonicalPath();
                } catch (IOException e) {
                    out.put(rel, k);
                    continue;
                }
                if (ancestors.contains(canon)) {
                    out.put(rel, k);
                    continue;
                }
                Set<String> next = new HashSet<>(ancestors);
                next.add(canon);
                collectPayloadFiles(k, rel, out, next);
            } else {
                out.put(rel, k);
            }
        }
    }

    /** SHA-256 of a file's bytes, lowercase hex. */
    private static String sha256Hex(File f) throws IOException {
        MessageDigest md;
        try {
            md = MessageDigest.getInstance("SHA-256");
        } catch (NoSuchAlgorithmException e) {
            throw new IOException("SHA-256 unavailable", e);
        }
        try (InputStream in = new FileInputStream(f)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) != -1) md.update(buf, 0, n);
        }
        byte[] digest = md.digest();
        StringBuilder sb = new StringBuilder(digest.length * 2);
        for (byte b : digest) {
            sb.append(Character.forDigit((b >> 4) & 0xF, 16));
            sb.append(Character.forDigit(b & 0xF, 16));
        }
        return sb.toString();
    }

    /** Recursive delete, for the step-4 recovery path in
     * setup(). Best-effort per entry: a file that refuses to
     * delete stays behind, and the re-verification that follows
     * the recovery copy will catch it as an extra or altered
     * file and fail closed. Symlinks are deleted as links and
     * never followed (audit AND-05): following one could delete
     * the contents of a directory outside the payload tree. */
    private static void deleteRecursively(File f) {
        if (f.isDirectory() && !isSymlink(f)) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File k : kids) deleteRecursively(k);
            }
        }
        f.delete();
    }

    /** True when f's last path component is a symlink: the
     * canonical path (every component resolved) differs from
     * the absolute path built on the canonical parent (last
     * component unresolved). java.io only — API 24-safe. */
    private static boolean isSymlink(File f) {
        try {
            File parent = f.getParentFile();
            if (parent == null) return false;
            File abs = new File(parent.getCanonicalFile(), f.getName());
            return !abs.getAbsolutePath().equals(f.getCanonicalPath());
        } catch (IOException e) {
            return false;
        }
    }

    /** Reads a whole small file's bytes (the setup marker).
     * java.io only: java.nio.file.Files is API 26+ on Android
     * and this app's floor is API 24 (audit AND-02). */
    private static byte[] readAllBytes(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
            return out.toByteArray();
        }
    }

    /** The per-install serve token: 64 lowercase hex chars from
     * SecureRandom (256 bits), generated on first use and kept in
     * serve-token.txt in the app's private files dir. serve
     * requires a token of at least 32 chars for the non-loopback
     * bind the laptop flow needs (audit AND-01). A stored token
     * that is missing or short is (re)generated. The token is
     * shown on the status line: the phone's owner reads it there
     * and types it into the laptop's --token flag — the screen is
     * the pairing channel. */
    private String serveToken() throws IOException {
        File f = new File(getFilesDir(), "serve-token.txt");
        if (f.exists()) {
            String t = new String(readAllBytes(f),
                    StandardCharsets.UTF_8).trim();
            if (t.length() >= 32) return t;
        }
        byte[] raw = new byte[32];
        new java.security.SecureRandom().nextBytes(raw);
        StringBuilder sb = new StringBuilder(64);
        for (byte b : raw) {
            sb.append(Character.forDigit((b >> 4) & 0xF, 16));
            sb.append(Character.forDigit(b & 0xF, 16));
        }
        String token = sb.toString();
        try (OutputStream out = new FileOutputStream(f)) {
            out.write(token.getBytes(StandardCharsets.UTF_8));
        }
        return token;
    }

    /** Start `iroh serve` in the background and show its address on
     * the status line. Reads the server's one stdout JSON line
     * ({"type":"listening","port":8471,"addresses":[...]}) and takes
     * the first non-loopback address. If no listening line arrives
     * within 15 s, or the process dies, the server is marked
     * unavailable and the app keeps working locally. */
    private void startServer() {
        try {
            String token = serveToken();
            List<String> cmd = new ArrayList<>();
            cmd.add(nodeBin.getAbsolutePath());
            // Hardening step 3 parity (audit AND-04): the serve
            // child gets the same V8 old-space cap as every other
            // node this app spawns.
            cmd.add("--max-old-space-size=" + NODE_MAX_OLD_SPACE_MB);
            cmd.add(new File(irohDir, "cli/iroh.js").getAbsolutePath());
            cmd.add("serve");
            // Audit AND-01: --host and --token are what make the
            // documented laptop flow real. serve's default bind
            // is loopback, and it refuses any non-loopback bind
            // without a token of at least 32 chars — passing only
            // --port left the server loopback-only while the
            // status line below advertised the first LAN address.
            cmd.add("--host");
            cmd.add("0.0.0.0");
            cmd.add("--port");
            cmd.add(String.valueOf(SERVER_PORT));
            cmd.add("--token");
            cmd.add(token);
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
                                serverStatus = " · Server on " + shown + ":" + port
                                        + " · token " + token;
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
                    // destroy(), not destroyForcibly(): the
                    // latter is API 26+ and this app's floor is
                    // API 24 (audit AND-02).
                    serverProcess.destroy();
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
     * guard; the work happens in runBoundedGuarded.
     *
     * Tree kill (25 Dec): the timeout path walks /proc and
     * kills the run's whole process tree before the reader is
     * stopped — see killProcessTree. */
    /** API 24-safe bounded wait (audit AND-02):
     * Process.waitFor(long, TimeUnit) is API 26+ on Android; on
     * the 24/25 floor it throws NoSuchMethodError — an Error,
     * escaping the catch (Exception) blocks — on the hot path
     * of every run. Polls exitValue() instead; 50 ms granularity
     * against a 30 s deadline costs nothing that matters. */
    private static boolean waitForTimeout(Process p, long seconds)
            throws InterruptedException {
        long deadline = System.currentTimeMillis() + seconds * 1000L;
        while (true) {
            try {
                p.exitValue();
                return true;
            } catch (IllegalThreadStateException e) {
                if (System.currentTimeMillis() >= deadline) return false;
                Thread.sleep(50);
            }
        }
    }

    private RunResult runBounded(Process p) throws InterruptedException {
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
        if (!waitForTimeout(p, RUN_TIMEOUT_SECONDS)) {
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

    private static final int TREE_KILL_PASSES = 3;
    private static final long TREE_KILL_PASS_PAUSE_MS = 50;

    /** Tree kill (25 Dec, Andy's order; Aether's design and her
     * closure criteria): on the timeout path, kill the run's
     * WHOLE process tree, not just the node pid — so the last
     * writer on the merged pipe dies, the pipe reaches EOF, and
     * the reader thread that fix 1 could only park actually
     * frees itself. Replaces the plain killProcess call on this
     * path; killProcess remains as the floor when anything here
     * fails.
     *
     * How: java.lang.Process offers no pid on Android (see the
     * ProcessHandle history on killProcess below), so the root
     * pid comes from reflection on the implementation's `pid`
     * field (reflectedPid), and the tree is walked in /proc:
     * one scan builds the pid -> {ppid, starttime} map, the
     * descendant set is computed from that single snapshot, and
     * victims are killed deepest-first. The root is NOT killed
     * until the final pass: it is the anchor the walk hangs
     * from, and a parent that dies early reparents its children
     * (to init), making them unwalkable. Because a program can
     * fork DURING the kill — a fork that lands between the scan
     * and the kill of its parent escapes that pass — the walk
     * repeats for TREE_KILL_PASSES passes, re-scanning each
     * time, so forks born in an earlier pass are caught by the
     * next. Named residual: a fork born during the FINAL pass,
     * in the window after its parent was scanned but before it
     * was killed, can still escape; if it holds the merged pipe
     * the reader stays parked until it exits (daemon, capped
     * buffer, live runs bounded by RUN_GUARD — the pre-tree-kill
     * residual, narrowed to that window, not eliminated).
     *
     * If reflection yields no pid, the fallback anchors on the
     * app itself: descendants of the app that were not in the
     * snapshot taken when this run started (beforeSnapshot)
     * belong to this run — runs are serialized by RUN_GUARD,
     * and the app's only other child, the local server, predates
     * the run and is in the snapshot. The fallback's own named
     * weakness: a child of the app spawned by anything else
     * during the run window would look like part of the run;
     * in this app nothing else spawns children during a run.
     * (In the fallback the run's root is likewise kept alive
     * until the final pass: it is a direct child of the app,
     * and its early death would reparent its children out of
     * the app's tree too.)
     *
     * Every victim's starttime is re-read immediately before
     * its kill: if the pid was recycled by an unrelated process
     * since the scan, the starttime differs and the pid is
     * skipped — a pid is never killed on scan data alone. The
     * app's own pid and pid <= 1 are never killed. The whole
     * attempt is wrapped in catch (Throwable): reflection
     * denied by hidden-API policy, /proc unreadable, races
     * with dying pids — any of it degrades to the plain
     * killProcess below, never to a crash. (Catching Throwable
     * rather than Exception is deliberate: the crash this
     * design replaces was an Error escaping a catch
     * (Exception).)
     *
     * /proc visibility: an app can read /proc entries for its
     * own process tree; other apps' processes may be hidden.
     * Our targets are our own descendants — the favourable
     * case — but the definitive proof is a device row, still
     * open; everything claimed here is desktop-harness evidence
     * until then. */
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

    /** Kills {pid, depth, starttime} victims deepest-first,
     * re-verifying each pid's starttime against the scan
     * immediately before killing it (a recycled pid has a
     * different starttime and is skipped). Never kills the
     * app's own pid or pid <= 1. */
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

    /** One /proc scan: pid -> {ppid, starttime} for every
     * process visible to the app. Processes that vanish
     * mid-scan are simply absent. */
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

    /** Reads /proc/<pid>/stat and returns {ppid, starttime},
     * or null if the process is gone. comm (field 2) can
     * contain spaces and parentheses, so fields are counted
     * from the LAST ')': the remainder starts at field 3
     * (state), ppid is the field after it, starttime is
     * field 22. */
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

    /** All descendants of root in the scan, as {pid, depth}
     * pairs (depth 1 = direct child). The descendant set is
     * computed from ONE snapshot, taken before anything is
     * killed: the moment a parent dies, its children are
     * reparented and the chain back to the root is gone. */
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

    /** The app's current descendant set, pid -> starttime,
     * snapshotted when a run starts; the tree kill's fallback
     * diffs against this (see killProcessTree). Empty on any
     * failure — the fallback then treats every descendant as
     * new, which is one reason the reflected-pid path is
     * primary. */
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

    /** The OS pid of a ProcessBuilder child, or -1 if it
     * cannot be had. java.lang.Process has no pid() on
     * Android (see the ProcessHandle history on killProcess
     * below), so this reads the `pid` field that libcore's
     * UNIXProcess implementation carries, walking the class
     * hierarchy. This is reflection into a non-SDK class:
     * hidden-API policy may deny it on some Android versions,
     * and the field may not exist on others. Every failure
     * returns -1 and the caller falls back — this must never
     * throw. */
    private static int reflectedPid(Process p) {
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

    /** Kills p on the timeout path. destroy() kills only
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
     * is no API level to gate it on. The /proc-walk tree kill
     * that replaces it landed 25 Dec as the separate change
     * above (killProcessTree); this plain kill remains as its
     * floor and for the cases the walk cannot reach.
     * (Process groups are not an option either: the child shares
     * the app's own process group, so a group kill would kill
     * the app.) */
    private static void killProcess(Process p) {
        // destroy(), not destroyForcibly() (27 Dec 2026, audit
        // AND-02): destroyForcibly is API 26+ on Android, and on
        // this app's API 24/25 floor the call would throw
        // NoSuchMethodError — an Error, escaping the surrounding
        // catch (Exception) blocks — the first time a program
        // timed out there. destroy() is the API-1 floor, is what
        // onDestroy already uses for the server process, and the
        // /proc tree walk in killProcessTree does the real tree
        // work before this floor is reached.
        p.destroy();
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
