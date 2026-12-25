package android.os;

import java.io.BufferedReader;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;

/** HARNESS SHIM ONLY — not app code. Maps the two android.os.Process
 * calls the app uses onto desktop Linux: myPid() from /proc/self/stat,
 * killProcess(pid) via /bin/kill -9. Exists so the verbatim-extracted
 * app code compiles and runs on the desktop JVM. */
public class Process {
    public static int myPid() {
        try {
            BufferedReader r = new BufferedReader(new InputStreamReader(
                    new FileInputStream("/proc/self/stat"), StandardCharsets.UTF_8));
            String line = r.readLine();
            r.close();
            return Integer.parseInt(line.substring(0, line.indexOf(' ')));
        } catch (Exception e) {
            return -1;
        }
    }

    public static void killProcess(int pid) {
        try {
            Runtime.getRuntime().exec(new String[]{"kill", "-9", String.valueOf(pid)}).waitFor();
        } catch (Exception ignored) {
        }
    }
}
