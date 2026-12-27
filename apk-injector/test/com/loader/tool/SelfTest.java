package com.loader.tool;

import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Paths;

/**
 * Command-line harness for {@link ElfPatcher}, used by CI to prove that the Java port behaves exactly like
 * injector/patch_main.py: the CI job patches the same input with both implementations, compares the bytes and then
 * runs the Python verifier over the Java output.
 *
 * <p>Not part of the APK: apk-injector/build_apk.sh compiles {@code src/} only, this lives under {@code test/}.
 *
 * <pre>java -cp build/selftest com.loader.tool.SelfTest in.so out.so libname.so [strategy]</pre>
 */
public final class SelfTest {

    private SelfTest() {}

    public static void main(String[] args) throws IOException {
        if (args.length < 3) {
            System.err.println("usage: SelfTest in.so out.so libname.so [strategy]");
            System.exit(2);
        }
        final byte[] src = Files.readAllBytes(Paths.get(args[0]));
        final String strategy = args.length > 3 ? args[3] : "auto";
        try {
            final ElfPatcher.Result r = "repatch".equals(strategy)
                    ? ElfPatcher.repatchInPlace(src, args[2])
                    : ElfPatcher.patch(src, args[2], strategy);
            try (OutputStream os = new FileOutputStream(args[1])) {
                os.write(r.data);
            }
            System.out.println("OK strategy=" + r.strategy + " bytes=" + r.data.length);
            System.out.println("detail: " + r.detail);
        } catch (IOException e) {
            System.err.println("FAILED: " + e.getMessage());
            System.err.println("--- layout ---");
            System.err.println(ElfPatcher.describe(src));
            System.exit(1);
        }
    }
}
