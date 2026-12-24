import java.io.*;

// True T7a re-check (25 Dec): the parent spawns a detached child that
// inherits the merged pipe, calls unref(), and EXITS immediately -
// the exact shape of the 24 Dec T7a defect. Expected with the fixed
// code: return in ~2 s (the post-exit drain grace), timedOut=false,
// exit=0, output intact.
public class T7aCheck {
    public static void main(String[] args) throws Exception {
        RunnerHarness h = new RunnerHarness();
        ProcessBuilder pb = new ProcessBuilder("/usr/bin/node", "-e",
            "const {spawn}=require('child_process');"
            + "const c=spawn('/usr/bin/node',['-e','setInterval(()=>{},1000)'],{stdio:['ignore',process.stdout,process.stderr]});"
            + "c.unref(); console.log('parent-exiting');");
        pb.redirectErrorStream(true);
        long t0 = System.currentTimeMillis();
        RunnerHarness.RunResult r = h.runBounded(pb.start());
        System.out.println("T7a-true: elapsed=" + (System.currentTimeMillis() - t0)
            + "ms timedOut=" + r.timedOut + " exit=" + r.exitValue
            + " output=[" + r.output.trim() + "]");
        System.out.println("T7A DONE");
    }
}
