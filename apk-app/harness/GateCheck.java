import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.Map;
import java.util.stream.Stream;

/**
 * GateCheck — desktop driver for the hardening step-4 payload
 * hash gate (harness/GateExtract.java, generated verbatim from
 * MainActivity by gen_gate_harness.py). Build/desktop evidence
 * only, never a device receipt — the same standing as the
 * runner harness.
 *
 * Usage: java GateCheck <assets-dir>
 *   <assets-dir> holds payload-manifest.sha256 and iroh/.
 *
 * Cases:
 *   1. the real payload tree verifies against the real
 *      generated manifest (expect: pass, null problem);
 *   2. one flipped byte in dist/iroh-node.js (expect: hash
 *      failure naming the file);
 *   3. cli/iroh.js deleted (expect: missing file);
 *   4. a rogue file added to the tree (expect: unexpected
 *      file);
 *   5. one manifest hash altered (expect: hash failure);
 *   6. empty manifest (expect: refused as empty).
 */
public class GateCheck {

    private static int passed = 0;
    private static int total = 0;

    private static void expect(String name, String problem, String mustContain) {
        total++;
        boolean ok = mustContain == null
                ? problem == null
                : problem != null && problem.contains(mustContain);
        if (ok) {
            passed++;
            System.out.println("PASS " + name + " -> " + problem);
        } else {
            System.out.println("FAIL " + name + " -> " + problem
                    + " (wanted " + (mustContain == null ? "a pass"
                            : "a problem containing \"" + mustContain + "\"") + ")");
        }
    }

    private static void copyTree(Path src, Path dst) throws IOException {
        try (Stream<Path> walk = Files.walk(src)) {
            for (Path p : (Iterable<Path>) walk::iterator) {
                Path q = dst.resolve(src.relativize(p).toString());
                if (Files.isDirectory(p)) {
                    Files.createDirectories(q);
                } else {
                    Files.copy(p, q);
                }
            }
        }
    }

    private static void deleteTree(Path root) throws IOException {
        if (!Files.exists(root)) return;
        try (Stream<Path> walk = Files.walk(root)) {
            walk.sorted(Comparator.reverseOrder())
                    .forEach(p -> {
                        try {
                            Files.delete(p);
                        } catch (IOException ignored) {
                        }
                    });
        }
    }

    public static void main(String[] args) throws Exception {
        File assets = new File(args[0]);
        File manifestFile = new File(assets, "payload-manifest.sha256");
        File payload = new File(assets, "iroh");
        Map<String, String> manifest;
        try (InputStream in = new FileInputStream(manifestFile)) {
            manifest = GateExtract.parsePayloadManifest(in);
        }
        System.out.println("manifest entries parsed: " + manifest.size());

        // 1. The real tree against the real manifest.
        expect("real payload verifies",
                GateExtract.verifyPayload(manifest, payload), null);

        Path tmp = Files.createTempDirectory("gatecheck");
        try {
            // 2. One flipped byte in the dist bundle.
            Path t2 = tmp.resolve("t2");
            copyTree(payload.toPath(), t2);
            Path bundle = t2.resolve("dist/iroh-node.js");
            byte[] bytes = Files.readAllBytes(bundle);
            bytes[100] ^= 0x01;
            Files.write(bundle, bytes);
            expect("flipped byte in dist/iroh-node.js",
                    GateExtract.verifyPayload(manifest, t2.toFile()),
                    "payload file failed its hash check: dist/iroh-node.js");

            // 3. A payload file deleted.
            Path t3 = tmp.resolve("t3");
            copyTree(payload.toPath(), t3);
            Files.delete(t3.resolve("cli/iroh.js"));
            expect("cli/iroh.js deleted",
                    GateExtract.verifyPayload(manifest, t3.toFile()),
                    "payload file missing: cli/iroh.js");

            // 4. A rogue file dropped into the tree.
            Path t4 = tmp.resolve("t4");
            copyTree(payload.toPath(), t4);
            Path rogue = t4.resolve("lib/rogue.js");
            Files.createDirectories(rogue.getParent());
            Files.write(rogue, "// dropped in after the build\n".getBytes("UTF-8"));
            expect("rogue file lib/rogue.js added",
                    GateExtract.verifyPayload(manifest, t4.toFile()),
                    "unexpected file in the payload tree: lib/rogue.js");

            // 5. A manifest entry altered.
            Map<String, String> tampered = new java.util.HashMap<>(manifest);
            String good = tampered.get("LICENSE");
            tampered.put("LICENSE",
                    (good.charAt(0) == '0' ? '1' : '0') + good.substring(1));
            expect("manifest hash for LICENSE altered",
                    GateExtract.verifyPayload(tampered, payload),
                    "payload file failed its hash check: LICENSE");

            // 6. Empty manifest.
            expect("empty manifest refused",
                    GateExtract.verifyPayload(new java.util.HashMap<>(), payload),
                    "payload manifest is empty");
        } finally {
            deleteTree(tmp);
        }

        System.out.println("GATECHECK: " + passed + "/" + total + " PASS");
        if (passed != total) System.exit(1);
    }
}
