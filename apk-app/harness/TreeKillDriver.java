import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;

public class TreeKillDriver {
    static final String NODE = "/usr/bin/node";

    static Process spawn(String... cmd) throws IOException {
        ProcessBuilder pb = new ProcessBuilder(cmd);
        pb.redirectErrorStream(true);
        return pb.start();
    }

    static int readerThreads() {
        int n = 0;
        for (Map.Entry<Thread, StackTraceElement[]> e : Thread.getAllStackTraces().entrySet()) {
            for (StackTraceElement el : e.getValue()) {
                if (el.getMethodName().equals("readCapped")) { n++; break; }
            }
        }
        return n;
    }

    static boolean alive(String pid) {
        return pid != null && !pid.isEmpty() && new File("/proc/" + pid).exists();
    }

    static String readFile(String path) {
        try {
            return new String(Files.readAllBytes(Paths.get(path)), StandardCharsets.UTF_8).trim();
        } catch (Exception e) { return ""; }
    }

    static void killPid(String pid) {
        try { Runtime.getRuntime().exec(new String[]{"kill", "-9", pid}).waitFor(); } catch (Exception ignored) {}
    }

    static int countSleep61() {
        int n = 0;
        File[] dirs = new File("/proc").listFiles();
        if (dirs == null) return 0;
        for (File d : dirs) {
            String name = d.getName();
            if (name.isEmpty() || !Character.isDigit(name.charAt(0))) continue;
            try {
                String cmd = readFile("/proc/" + name + "/cmdline").replace('\0', ' ');
                if (cmd.contains("sleep 61")) n++;
            } catch (Exception ignored) {}
        }
        return n;
    }

    static void report(String name, long t0, TreeKillExtract.RunResult r) {
        System.out.println(name + ": elapsed=" + (System.currentTimeMillis() - t0)
            + "ms timedOut=" + r.timedOut + " exit=" + r.exitValue + " outputLen=" + r.output.length());
    }

    // Program A: parent prints its pid, spawns a DETACHED grandchild that
    // writes its own pid to a marker file and holds the merged pipe, parent hangs.
    static final String PROG_A =
        "const {spawn}=require('child_process');"
        + "console.log('ROOTPID='+process.pid);"
        + "const g=spawn('/usr/bin/node',['-e',\"require('fs').writeFileSync('/tmp/tk-a-gc.txt',String(process.pid)); setInterval(()=>{},1000)\"],{detached:true,stdio:['ignore',process.stdout,process.stderr]});"
        + "g.unref(); setInterval(()=>{},1000);";

    public static void main(String[] args) throws Exception {
        String mode = args.length > 0 ? args[0] : "full";
        TreeKillExtract h = new TreeKillExtract();
        System.out.println("MODE=" + mode);

        // Diagnostic: does reflectedPid work in this JVM mode?
        Process diag = spawn(NODE, "-e", "console.log(process.pid)");
        String diagOut = new String(diag.getInputStream().readAllBytes(), StandardCharsets.UTF_8).trim();
        diag.waitFor();
        System.out.println("DIAG reflectedPid=" + TreeKillExtract.reflectedPid(diag)
            + " (process is dead; field read is on the object) actualPrintedPid=" + diagOut);
        Process diag2 = spawn(NODE, "-e", "setInterval(()=>{},1000)");
        Thread.sleep(300);
        int rp = TreeKillExtract.reflectedPid(diag2);
        System.out.println("DIAG2 reflectedPidOnLive=" + rp);
        diag2.destroyForcibly(); diag2.waitFor();

        int baseline = readerThreads();
        System.out.println("BASELINE readerThreads=" + baseline);

        if (mode.equals("full")) {
            // ---- OLD control (pre-tree-kill code), case A ----
            OldExtract old = new OldExtract();
            new File("/tmp/tk-a-gc.txt").delete();
            long t0 = System.currentTimeMillis();
            OldExtract.RunResult ro = old.runBounded(spawn(NODE, "-e", PROG_A));
            String gpid = readFile("/tmp/tk-a-gc.txt");
            boolean gAlive = alive(gpid);
            Thread.sleep(700);
            int readers = readerThreads();
            System.out.println("CASE A-OLD: elapsed=" + (System.currentTimeMillis() - t0)
                + "ms timedOut=" + ro.timedOut + " grandchildPid=" + gpid
                + " grandchildAlive=" + gAlive + " readerThreadsAfter=" + readers
                + " (baseline=" + baseline + ") EXPECTED grandchildAlive=true, readers=baseline+1 (parked)");
            if (gAlive) killPid(gpid);
            Thread.sleep(700);
            System.out.println("CASE A-OLD cleanup: readerThreadsAfterGrandchildKilled=" + readerThreads());
        }

        // ---- Case D setup: unrelated sleeper, spawned BEFORE the run ----
        new File("/tmp/tk-sleeper.txt").delete();
        ProcessBuilder spb = new ProcessBuilder("sh", "-c", "echo $$ >> /tmp/tk-sleeper.txt; exec sleep 300");
        spb.redirectOutput(new File("/tmp/tk-sleeper-out.txt"));
        spb.redirectErrorStream(true);
        spb.start();
        Thread.sleep(400);
        String sleeperPid = readFile("/tmp/tk-sleeper.txt");
        System.out.println("CASE D sleeperPid=" + sleeperPid + " aliveBefore=" + alive(sleeperPid));

        // ---- Case A NEW: timeout + detached grandchild holding the pipe ----
        new File("/tmp/tk-a-gc.txt").delete();
        long t0 = System.currentTimeMillis();
        TreeKillExtract.RunResult r = h.runBounded(spawn(NODE, "-e", PROG_A));
        long elapsedA = System.currentTimeMillis() - t0;
        String gpid = readFile("/tmp/tk-a-gc.txt");
        boolean gAlive = alive(gpid);
        Thread.sleep(700);
        int readersAfter = readerThreads();
        String rootPid = "";
        for (String line : r.output.split("\n")) if (line.startsWith("ROOTPID=")) rootPid = line.substring(8).trim();
        System.out.println("CASE A-NEW: elapsed=" + elapsedA + "ms timedOut=" + r.timedOut
            + " rootPidFromOutput=" + rootPid + " grandchildPid=" + gpid
            + " grandchildAlive=" + gAlive + " readerThreadsAfter=" + readersAfter
            + " (baseline=" + baseline + ") BAR: grandchildAlive=false AND readerThreadsAfter=baseline");

        // ---- Case A-NEXT (Aether's CASE7 bar): a following run must show
        // exactly ONE live reader (its own) — no parked reader carried over.
        final int[] duringCount = new int[1];
        Thread nextRun = new Thread(() -> {
            try {
                Process p = spawn(NODE, "-e", "setTimeout(()=>{console.log('next-done')},5000);");
                TreeKillExtract.RunResult rn = h.runBounded(p);
                System.out.println("CASE A-NEXT run: timedOut=" + rn.timedOut + " exit=" + rn.exitValue);
            } catch (Exception e) { System.out.println("CASE A-NEXT err: " + e); }
        });
        nextRun.start();
        Thread.sleep(1000);
        duringCount[0] = readerThreads();
        nextRun.join();
        System.out.println("CASE A-NEXT: liveReaderThreads@1sIntoNextRun=" + duringCount[0]
            + " BAR: =1 (only the next run's own reader)");

        System.out.println("CASE D: sleeperAliveAfterTreeKill=" + alive(sleeperPid) + " (must be true)");

        if (mode.equals("full")) {
            // ---- Case B regressions ----
            t0 = System.currentTimeMillis();
            r = h.runBounded(spawn(NODE, "-e", "process.stderr.write('x'.repeat(500000)); setInterval(()=>{},1000);"));
            report("CASE B1 flood", t0, r);
            t0 = System.currentTimeMillis();
            r = h.runBounded(spawn(NODE, "-e", "while(true){}"));
            report("CASE B2 spin", t0, r);
            t0 = System.currentTimeMillis();
            r = h.runBounded(spawn(NODE, "-e", "process.exit(3)"));
            report("CASE B3 exit3", t0, r);
            t0 = System.currentTimeMillis();
            r = h.runBounded(spawn(NODE, "-e", "process.stdout.write('y'.repeat(500000));"));
            report("CASE B4 instant-flood", t0, r);

            // ---- Case C1: grandchild exits before the parent; normal exit ----
            t0 = System.currentTimeMillis();
            r = h.runBounded(spawn(NODE, "-e",
                "const {spawn}=require('child_process');"
                + "spawn('/usr/bin/node',['-e','setTimeout(()=>{},2000)'],{stdio:'ignore'});"
                + "setTimeout(()=>{console.log('c1-done')},4000);"));
            report("CASE C1 grandchild-exits-first", t0, r);
        }

        // ---- Case C2: grandchild already dead when the timeout fires ----
        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(NODE, "-e",
            "const {spawn}=require('child_process');"
            + "spawn('/usr/bin/node',['-e','setTimeout(()=>{},2000)'],{stdio:'ignore'});"
            + "setInterval(()=>{},1000);"));
        report("CASE C2 timeout-grandchild-already-dead", t0, r);

        // ---- Case F: fork storm ----
        Runtime.getRuntime().exec(new String[]{"rm", "-rf", "/tmp/forkstorm"}).waitFor();
        int sleep61Base = countSleep61();
        String progF =
            "const {spawn}=require('child_process');"
            + "require('fs').mkdirSync('/tmp/forkstorm',{recursive:true});"
            + "console.log('ROOTPID='+process.pid);"
            + "setInterval(()=>{ spawn('/bin/sh',['-c','echo $$ >> /tmp/forkstorm/pids; sleep 61'],{stdio:['ignore',process.stdout,process.stderr]}); },150);"
            + "setInterval(()=>{},1000);";
        t0 = System.currentTimeMillis();
        r = h.runBounded(spawn(NODE, "-e", progF));
        long elapsedF = System.currentTimeMillis() - t0;
        Thread.sleep(1500);
        String pidsRaw = readFile("/tmp/forkstorm/pids");
        String[] pids = pidsRaw.isEmpty() ? new String[0] : pidsRaw.split("\\s+");
        int markerAlive = 0;
        for (String pid : pids) if (alive(pid)) markerAlive++;
        int sleep61After = countSleep61();
        System.out.println("CASE F fork-storm: elapsed=" + elapsedF + "ms timedOut=" + r.timedOut
            + " forkedShPids=" + pids.length + " markerPidsAliveAfter=" + markerAlive
            + " sleep61Procs baseline=" + sleep61Base + " after=" + sleep61After);
        // cleanup of any stragglers (after measuring)
        for (String pid : pids) if (alive(pid)) killPid(pid);
        try { Runtime.getRuntime().exec(new String[]{"pkill", "-9", "-f", "sleep 61"}).waitFor(); } catch (Exception ignored) {}
        Thread.sleep(300);
        System.out.println("CASE F post-cleanup: sleep61Procs=" + countSleep61());

        if (alive(sleeperPid)) killPid(sleeperPid);
        System.out.println("DRIVER DONE mode=" + mode);
    }
}
