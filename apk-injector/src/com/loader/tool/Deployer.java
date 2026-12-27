package com.loader.tool;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * On-device replacement for injector/deploy_adb.py: patches the game's own libmain.so with {@link ElfPatcher}, writes
 * it back, drops the payload next to it and keeps a backup so everything can be undone.
 *
 * <p>Requires root (the native lib directory under /data/app belongs to the system). Works with a temporary root: the
 * whole deployment happens inside one {@code su} session, nothing is installed, and every write goes through a
 * temporary file plus {@code mv} so a crash mid-write can never leave a half-written libmain.so that stops the game
 * from starting.
 *
 * <p>Anti-forensics option ({@code cleanupAfterSec}): after the game is up, the original libmain.so is renamed back
 * over the patched one and the payload is deleted. The running process already has both mapped, so the mod keeps
 * working while the files on disk are pristine again - file-hash checks and "extra library in lib dir" checks then see
 * nothing. Caveat: the next launch starts without the mod, redeploy to play again.
 */
final class Deployer {

    static final String PKG = "com.axlebolt.standoff2";
    private static final String BACKUP = "/data/local/tmp/.sobak";
    private static final String PAYLOAD_ASSET = "payload.so";

    private Deployer() {}

    static final class DeployResult {
        boolean ok;
        String log;
        String payloadName;
    }

    /** Copies the bundled payload out of the APK assets into the app cache (root reads it from there). */
    static File materialisePayload(Context ctx) throws IOException {
        final File out = new File(ctx.getCacheDir(), PAYLOAD_ASSET);
        try (InputStream in = ctx.getAssets().open(PAYLOAD_ASSET);
             OutputStream os = new FileOutputStream(out)) {
            final byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) os.write(buf, 0, n);
        }
        return out;
    }

    static String probe() {
        final String script = String.join("\n",
                "echo '== root'; id",
                "PKG=" + PKG,
                "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                "echo \"== apk $APK\"",
                "dumpsys package $PKG | grep -E 'versionName|primaryCpuAbi' | head -4",
                "DIR=\"${APK%/base.apk}/lib/arm64\"",
                "echo \"== dir $DIR\"; ls -laZ \"$DIR\" | head -12",
                "echo '== sizes'; stat -c '%n %s' \"$DIR/libunity.so\" \"$DIR/libmain.so\" 2>/dev/null",
                "echo '== backup'; ls -la " + BACKUP + " 2>/dev/null || echo 'нет бэкапа'",
                "echo '== selinux'; getenforce");
        try {
            return runRoot(script);
        } catch (IOException | InterruptedException e) {
            return "ошибка: " + e;
        }
    }

    /**
     * Copies the game's libmain.so to shared storage, so a patch that does not fit this build can be diagnosed on a PC
     * instead of guessing from screenshots.
     */
    static String dumpLibmain() {
        final String out = "/sdcard/Download/libmain.so";
        final String script = String.join("\n",
                "set -e",
                "PKG=" + PKG,
                "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                "DIR=\"${APK%/base.apk}/lib/arm64\"",
                "mkdir -p /sdcard/Download",
                "cp -f \"$DIR/libmain.so\" " + out,
                "chmod 644 " + out,
                "echo \"saved: " + out + "\"",
                "sha256sum " + out,
                "stat -c 'размер %s байт' " + out);
        try {
            return runRoot(script);
        } catch (IOException | InterruptedException e) {
            return "ошибка: " + e;
        }
    }

    static DeployResult deploy(Context ctx, String payloadName, int cleanupAfterSec) {
        final DeployResult res = new DeployResult();
        final StringBuilder log = new StringBuilder();
        res.payloadName = payloadName;
        try {
            final File payload = materialisePayload(ctx);
            final File cache = ctx.getCacheDir();
            final File current = new File(cache, "libmain.current.so");
            final File orig = new File(cache, "libmain.orig.so");
            final File patched = new File(cache, "libmain.patched.so");
            final File apkCopy = new File(cache, "base.apk");
            final int uid = android.os.Process.myUid();

            // 1) root collects the facts: the lib dir, the file the game actually loads, and every APK of the package
            final String prep = String.join("\n",
                    "set -e",
                    "PKG=" + PKG,
                    "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                    "DIR=\"${APK%/base.apk}/lib/arm64\"",
                    "[ -f \"$DIR/libmain.so\" ] || { echo 'ERR: нет libmain.so в lib dir'; exit 1; }",
                    "mkdir -p " + BACKUP,
                    "cp -f \"$DIR/libmain.so\" '" + current.getAbsolutePath() + "'",
                    "chmod 644 '" + current.getAbsolutePath() + "'",
                    "chown " + uid + ":" + uid + " '" + current.getAbsolutePath() + "'",
                    "echo \"DIR=$DIR\"",
                    "echo \"UNITY_SIZE=$(stat -c %s \"$DIR/libunity.so\" 2>/dev/null || echo 0)\"",
                    "pm path $PKG | sed 's/^package:/APK=/'");
            final String prepOut = runRoot(prep);
            log.append(prepOut).append('\n');
            String dir = null;
            final List<String> apks = new ArrayList<>();
            for (String line : prepOut.split("\n")) {
                final String t = line.trim();
                if (t.startsWith("DIR=")) dir = t.substring(4);
                else if (t.startsWith("APK=")) apks.add(t.substring(4));
            }
            if (dir == null || !current.isFile()) {
                res.ok = false;
                res.log = log.append("не удалось прочитать lib dir игры (root?)").toString();
                return res;
            }

            // 2) which file is the truth?
            //
            // The library the game loads lives in the lib dir, but the pristine copy of *that* library can sit in any
            // APK of the package (base.apk and the ABI split both carry a libmain.so, and they are not always the same
            // file - on this device base.apk's copy has a PT_NOTE and a different phdr table than the loaded one).
            // So: every candidate is patched and compared with the file on disk; the one whose patched image matches
            // the device (outside the bytes we deliberately change) is the library that is actually loaded.
            final byte[] currentBytes = readAll(current);
            final List<byte[]> candidates = new ArrayList<>();
            for (String apkPath : apks) {
                try {
                    candidates.addAll(extractAll(new File(apkPath), cache, apkCopy, uid, log));
                } catch (IOException e) {
                    log.append("APK ").append(apkPath).append(": ").append(e.getMessage()).append('\n');
                }
            }
            log.append("файл игры: ").append(currentBytes.length).append(" байт, ")
               .append(ElfPatcher.alreadyPatched(currentBytes) ? "уже пропатчен" : "оригинал").append(", кандидатов из APK: ")
               .append(candidates.size()).append('\n');

            final byte[] source = chooseSource(currentBytes, candidates, payloadName, log);
            ElfPatcher.Result pr = null;
            if (source != null) {
                // 3) patch; the patcher picks whichever injection strategy this library supports
                try (OutputStream os = new FileOutputStream(orig)) {
                    os.write(source);
                }
                try {
                    pr = ElfPatcher.patch(source, payloadName, "auto");
                } catch (IOException e) {
                    log.append("патч не удался: ").append(e.getMessage()).append('\n')
                       .append("--- разбор оригинала ---\n").append(ElfPatcher.describe(source)).append('\n');
                }
            }
            if (pr == null) {
                // No usable original: the file is patched and no APK carries this exact library. Re-point the stub that
                // is already inside it at the new payload instead of giving up - the backup is left untouched, because
                // guessing it would turn "restore original" into a way to install the wrong library.
                try {
                    pr = ElfPatcher.repatchInPlace(currentBytes, payloadName);
                    log.append("оригинал не найден, переиспользую уже стоящий стаб\n");
                } catch (IOException e) {
                    res.ok = false;
                    res.log = log.append("патч не удался: ").append(e.getMessage()).append('\n')
                            .append(ElfPatcher.describe(currentBytes)).toString();
                    return res;
                }
            }
            try (OutputStream os = new FileOutputStream(patched)) {
                os.write(pr.data);
            }
            log.append("патч: ").append(pr.detail).append('\n');

            // 4) refresh the on-device backup with the pristine bytes, so restore is always correct
            if (source != null) {
                log.append(runRoot(String.join("\n",
                        "cp -f '" + orig.getAbsolutePath() + "' " + BACKUP + "/libmain.so.orig",
                        "chmod 600 " + BACKUP + "/libmain.so.orig",
                        "echo \"backup sha256: $(sha256sum " + BACKUP + "/libmain.so.orig | cut -d' ' -f1)\""))).append('\n');
            } else {
                log.append("бэкап не тронут: оригинал этого файла найти не удалось\n");
            }

            // 5) install: temp file + mv, never a partially written libmain.so. No && chains: this script runs with
            //    set -e, and a failing test there aborted the whole install without a word (that is exactly what
            //    happened on the device: "установка не подтверждена" and no device hashes in the log).
            final String install = String.join("\n",
                    "set -e",
                    "DIR='" + dir + "'",
                    "am force-stop " + PKG,
                    "sleep 1",
                    "OLD=$(cat " + BACKUP + "/payload.name 2>/dev/null || true)",
                    "if [ -n \"$OLD\" ] && [ \"$OLD\" != \"" + payloadName + "\" ]; then rm -f \"$DIR/$OLD\"; fi",
                    "cp -f '" + patched.getAbsolutePath() + "' \"$DIR/.lm.new\"",
                    "cp -f '" + payload.getAbsolutePath() + "' \"$DIR/.pl.new\"",
                    "chmod 755 \"$DIR/.lm.new\" \"$DIR/.pl.new\"",
                    "chown system:system \"$DIR/.lm.new\" \"$DIR/.pl.new\" 2>/dev/null || true",
                    "chcon u:object_r:apk_data_file:s0 \"$DIR/.lm.new\" \"$DIR/.pl.new\" 2>/dev/null || true",
                    "mv -f \"$DIR/.pl.new\" \"$DIR/" + payloadName + "\"",
                    "mv -f \"$DIR/.lm.new\" \"$DIR/libmain.so\"",
                    "sync",
                    "echo '" + payloadName + "' > " + BACKUP + "/payload.name",
                    "rm -f '" + orig.getAbsolutePath() + "' '" + patched.getAbsolutePath() + "' '" + current.getAbsolutePath() + "'",
                    "echo '== device hashes'",
                    "sha256sum \"$DIR/libmain.so\" \"$DIR/" + payloadName + "\"");
            final String instOut = runRoot(install);
            log.append(instOut).append('\n');

            // 6) verify the hashes the device reports against what we computed
            final String wantMain = sha256(pr.data);
            final String wantPayload = sha256(readAll(payload));
            final boolean hashesOk = instOut.contains(wantMain) && instOut.contains(wantPayload);
            log.append("sha256 libmain: ").append(wantMain, 0, 16).append("... ")
               .append(hashesOk ? "OK" : "НЕ СОВПАЛО").append('\n');

            res.ok = hashesOk;
            if (!res.ok) {
                log.append("установка не подтверждена — запусти восстановление, чтобы не оставить игру нерабочей\n");
                res.log = log.toString();
                return res;
            }

            if (cleanupAfterSec > 0) {
                log.append("через ").append(cleanupAfterSec)
                   .append(" с оригинальный libmain.so вернётся, payload будет удалён из lib dir (мод продолжит работать в памяти)\n");
            }
            res.log = log.toString();
            return res;
        } catch (IOException | InterruptedException | RuntimeException e) {
            res.ok = false;
            res.log = log.append("ошибка: ").append(e).toString();
            return res;
        }
    }

    /**
     * Picks the pristine library that corresponds to what the device currently has: the file itself when it is not
     * patched, otherwise the APK candidate whose patched image reproduces the device file outside the patch sites.
     */
    static byte[] chooseSource(byte[] current, List<byte[]> candidates, String payloadName, StringBuilder log) {
        if (!ElfPatcher.alreadyPatched(current)) {
            log.append("источник: файл игры (не пропатчен)\n");
            return current;
        }
        for (byte[] cand : candidates) {
            if (ElfPatcher.alreadyPatched(cand)) continue;
            try {
                final ElfPatcher.Result trial = ElfPatcher.patch(cand, payloadName, "auto");
                if (trial.matchesPatched(current)) {
                    log.append("источник: копия из APK (").append(cand.length).append(" байт, стратегия ")
                       .append(trial.strategy).append(") совпала с файлом на диске\n");
                    return cand;
                }
            } catch (IOException ignored) {
                // this candidate cannot be patched at all - it is not our library
            }
        }
        return null;
    }

    /** Every libmain.so inside one APK (base.apk usually has one) - read directly, root copy only as a fallback. */
    static List<byte[]> extractAll(File apk, File cache, File apkCopy, int uid, StringBuilder log)
            throws IOException {
        final List<byte[]> out = new ArrayList<>();
        try {
            collectLibmain(apk, out);
            return out;
        } catch (IOException direct) {
            log.append("APK ").append(apk.getName()).append(" напрямую не читается (").append(direct.getMessage())
               .append("), копирую через root\n");
            try {
                runRoot(String.join("\n",
                        "cp -f '" + apk.getAbsolutePath() + "' '" + apkCopy.getAbsolutePath() + "'",
                        "chmod 644 '" + apkCopy.getAbsolutePath() + "'",
                        "chown " + uid + ":" + uid + " '" + apkCopy.getAbsolutePath() + "'"));
                collectLibmain(apkCopy, out);
            } catch (InterruptedException ie) {
                Thread.currentThread().interrupt();
                throw new IOException("root прерван");
            } finally {
                try {
                    runRoot("rm -f '" + apkCopy.getAbsolutePath() + "'");
                } catch (InterruptedException ie) {
                    Thread.currentThread().interrupt();
                }
            }
            return out;
        }
    }

    private static void collectLibmain(File apk, List<byte[]> out) throws IOException {
        try (java.util.zip.ZipFile zip = new java.util.zip.ZipFile(apk)) {
            final java.util.Enumeration<? extends java.util.zip.ZipEntry> e = zip.entries();
            while (e.hasMoreElements()) {
                final java.util.zip.ZipEntry z = e.nextElement();
                final String n = z.getName();
                if (!n.startsWith("lib/") || !n.endsWith("/libmain.so")) continue;
                try (InputStream in = zip.getInputStream(z)) {
                    final byte[] data = readAll(in, (int) Math.max(1, z.getSize()));
                    if (data.length > 64 && data[0] == 0x7F && data[1] == 'E' && data[2] == 'L' && data[3] == 'F') {
                        out.add(data);
                    }
                }
            }
        }
    }

    /**
     * Restores the stock libmain.so and deletes the payload from disk. The game keeps both libraries mapped, so the mod
     * stays alive - but the files are pristine again.
     *
     * <p>Ends with a verdict instead of "probably fine": the on-disk hash must equal the backup, the payload file must
     * be gone, and if the game is running its maps are checked to show whether the mod is still loaded.
     */
    static String cleanup(Context ctx, boolean forceStop) {
        String payloadSha = "";
        try {
            payloadSha = sha256(readAll(ctx.getAssets().open(PAYLOAD_ASSET)));
        } catch (IOException ignored) {
            // no payload in the APK: the hash check is simply skipped, the recorded name still applies
        }
        final String script = String.join("\n",
                "PKG=" + PKG,
                "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                "DIR=\"${APK%/base.apk}/lib/arm64\"",
                "BK=" + BACKUP,
                "[ -f \"$BK/libmain.so.orig\" ] || { echo 'ERR: нет бэкапа'; exit 1; }",
                forceStop ? "am force-stop $PKG; sleep 1" : "true",
                "NAME=$(cat \"$BK/payload.name\" 2>/dev/null)",
                // The recorded name can be lost (or wrong after a failed run), so the payload is also identified by
                // its own hash: nothing of the game has the same sha256, so this can only ever remove our file.
                "PAY='" + payloadSha + "'",
                "cp -f \"$BK/libmain.so.orig\" \"$DIR/.lm.new\"",
                "chmod 755 \"$DIR/.lm.new\"",
                "chown system:system \"$DIR/.lm.new\" 2>/dev/null || true",
                "chcon u:object_r:apk_data_file:s0 \"$DIR/.lm.new\" 2>/dev/null || true",
                "mv -f \"$DIR/.lm.new\" \"$DIR/libmain.so\"",
                "[ -n \"$NAME\" ] && rm -f \"$DIR/$NAME\"",
                "if [ -n \"$PAY\" ]; then",
                "  for f in \"$DIR\"/lib*.so; do",
                "    [ -e \"$f\" ] || continue",
                "    if [ \"$(sha256sum \"$f\" | cut -d' ' -f1)\" = \"$PAY\" ]; then rm -f \"$f\"; echo \"удалён payload: $f\"; fi",
                "  done",
                "fi",
                "rm -f \"$BK/payload.name\"",
                "sync",
                "echo '== файлы'",
                "ls -la \"$DIR\" | head -12",
                "echo '== хеши'",
                "sha256sum \"$BK/libmain.so.orig\" \"$DIR/libmain.so\"",
                "echo '== вердикт'",
                "A=$(sha256sum \"$BK/libmain.so.orig\" | cut -d' ' -f1)",
                "B=$(sha256sum \"$DIR/libmain.so\" | cut -d' ' -f1)",
                "if [ \"$A\" = \"$B\" ]; then echo 'libmain.so на диске: оригинал'; else echo 'libmain.so на диске: НЕ оригинал'; fi",
                "if [ -n \"$NAME\" ] && [ -e \"$DIR/$NAME\" ]; then echo 'payload на диске: ещё лежит'; else echo 'payload на диске: удалён'; fi",
                "PID=$(pidof $PKG 2>/dev/null || true)",
                "if [ -z \"$PID\" ]; then echo 'игра не запущена: следующий старт будет чистым'; exit 0; fi",
                "if [ -n \"$NAME\" ] && grep -q \"$NAME\" /proc/$PID/maps 2>/dev/null; then "
                    + "echo \"мод в памяти (pid $PID): активен\"; else echo \"мод в памяти (pid $PID): не отображён\"; fi");
        try {
            return runRoot(script);
        } catch (IOException | InterruptedException e) {
            return "ошибка: " + e;
        }
    }

    static void launchGame() {
        try {
            runRoot("cmd package resolve-activity --brief " + PKG
                    + " | tail -n 1 | xargs -r am start -n");
        } catch (IOException | InterruptedException ignored) {
            // the user can start the game by hand
        }
    }

    /**
     * Copies the mod's diagnostics report out of the game's data dir to Download, where any file manager (and the chat
     * app) can reach it. The game process cannot write to shared storage itself, root can.
     */
    static String fetchReport() throws IOException, InterruptedException {
        final String src = "/data/data/" + PKG + "/files/standoff_report.txt";
        final String dst = "/sdcard/Download/standoff_report.txt";
        final String out = runRoot(String.join("\n",
                "if [ -f " + src + " ]; then",
                "  cp -f " + src + " " + dst,
                "  chmod 644 " + dst,
                "  echo OK: " + dst + " ($(wc -c < " + dst + ") байт)",
                "  echo '--- начало отчёта ---'",
                "  head -n 40 " + dst,
                "else",
                "  echo 'отчёта нет: мод ещё не запускался в игре (отчёт пишется через ~45 с после входа в матч)'",
                "fi"));
        return out.trim();
    }

    static String randomPayloadName() {
        final StringBuilder sb = new StringBuilder("lib");
        final String alphabet = "abcdef0123456789";
        final java.util.Random r = new java.util.Random();
        for (int i = 0; i < 8; i++) sb.append(alphabet.charAt(r.nextInt(alphabet.length())));
        return sb.append(".so").toString();
    }

    // ---- helpers ---------------------------------------------------------

    private static String runRoot(String script) throws IOException, InterruptedException {
        final Process p = new ProcessBuilder("su").redirectErrorStream(true).start();
        try (OutputStream os = p.getOutputStream()) {
            os.write(script.getBytes("UTF-8"));
            os.write('\n');
        }
        final ByteArrayOutputStream buf = new ByteArrayOutputStream();
        try (InputStream in = p.getInputStream()) {
            final byte[] b = new byte[1 << 13];
            int n;
            while ((n = in.read(b)) > 0) buf.write(b, 0, n);
        }
        p.waitFor();
        return buf.toString("UTF-8");
    }

    private static byte[] readAll(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return readAll(in, (int) Math.max(1, f.length()));
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        return readAll(in, 1 << 16);
    }

    private static byte[] readAll(InputStream in, int hint) throws IOException {
        final ByteArrayOutputStream buf = new ByteArrayOutputStream(hint);
        final byte[] b = new byte[1 << 16];
        int n;
        while ((n = in.read(b)) > 0) buf.write(b, 0, n);
        return buf.toByteArray();
    }

    static String sha256(byte[] data) {
        try {
            final MessageDigest md = MessageDigest.getInstance("SHA-256");
            final byte[] h = md.digest(data);
            final StringBuilder sb = new StringBuilder();
            for (byte b : h) sb.append(String.format(Locale.US, "%02x", b));
            return sb.toString();
        } catch (Exception e) {
            return "";
        }
    }
}
