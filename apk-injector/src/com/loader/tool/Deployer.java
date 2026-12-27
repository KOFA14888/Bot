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

    /** Extracts lib/arm64/libmain.so from the game's base.apk and writes it to {@code out}. */
    static byte[] extractOriginal(File apk, File out) throws IOException {
        try (java.util.zip.ZipFile zip = new java.util.zip.ZipFile(apk)) {
            java.util.zip.ZipEntry found = null;
            final java.util.Enumeration<? extends java.util.zip.ZipEntry> e = zip.entries();
            while (e.hasMoreElements()) {
                final java.util.zip.ZipEntry z = e.nextElement();
                final String n = z.getName();
                if (n.endsWith("/libmain.so") && n.startsWith("lib/")) { found = z; break; }
            }
            if (found == null) throw new IOException("в base.apk нет lib/*/libmain.so");
            try (InputStream in = zip.getInputStream(found)) {
                final byte[] data = readAll(in);
                if (data.length < 64 || data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') {
                    throw new IOException("libmain.so внутри APK не ELF");
                }
                try (OutputStream os = new FileOutputStream(out)) {
                    os.write(data);
                }
                return data;
            }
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
            final File orig = new File(cache, "libmain.orig.so");
            final File patched = new File(cache, "libmain.patched.so");
            final File apkCopy = new File(cache, "base.apk");
            final int uid = android.os.Process.myUid();

            // 1) root hands us the game's own base.apk; the *pristine* libmain.so is taken from it.
            //
            // Taking the original from the file system instead is how the previous build broke: after a successful
            // deploy the file on disk is patched, so a re-deploy would patch a patched library (DT_RELACOUNT already
            // spent) and any backup made at that moment would contain the patched file too - a poisoned backup that
            // also breaks "restore original". base.apk is the only trustworthy source, and it also heals an already
            // poisoned backup on the device.
            final String prep = String.join("\n",
                    "set -e",
                    "PKG=" + PKG,
                    "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                    "DIR=\"${APK%/base.apk}/lib/arm64\"",
                    "[ -f \"$DIR/libmain.so\" ] || { echo 'ERR: нет libmain.so'; exit 1; }",
                    "mkdir -p " + BACKUP,
                    "echo \"DIR=$DIR\"",
                    "echo \"APK=$APK\"",
                    "echo \"SIZE_APK=$(stat -c %s \"$APK\")\"",
                    "echo \"UNITY_SIZE=$(stat -c %s \"$DIR/libunity.so\" 2>/dev/null || echo 0)\"");
            final String prepOut = runRoot(prep);
            log.append(prepOut).append('\n');
            String dir = null;
            for (String line : prepOut.split("\n")) {
                if (line.startsWith("DIR=")) dir = line.substring(4).trim();
            }
            if (dir == null) {
                res.ok = false;
                res.log = log.append("не удалось найти lib dir игры (root?)").toString();
                return res;
            }

            // 2) pull libmain.so straight out of base.apk (no unzip binary on the device, no 1 GB copy when the app
            //    may open its own APK - it usually can, base.apk is world readable; the root copy is only a fallback)
            String apkPath = null;
            for (String line : prepOut.split("\n")) {
                if (line.startsWith("APK=")) apkPath = line.substring(4).trim();
            }
            byte[] origBytes;
            try {
                if (apkPath == null) throw new IOException("путь к base.apk не получен");
                origBytes = extractOriginal(new File(apkPath), orig);
            } catch (IOException direct) {
                log.append("base.apk напрямую не читается (").append(direct.getMessage()).append("), копирую через root\n");
                runRoot(String.join("\n",
                        "set -e",
                        "cp -f '" + (apkPath == null ? "" : apkPath) + "' '" + apkCopy.getAbsolutePath() + "'",
                        "chmod 644 '" + apkCopy.getAbsolutePath() + "'",
                        "chown " + uid + ":" + uid + " '" + apkCopy.getAbsolutePath() + "'"));
                origBytes = extractOriginal(apkCopy, orig);
                runRoot("rm -f '" + apkCopy.getAbsolutePath() + "'");
            }
            log.append("оригинал из base.apk: ").append(origBytes.length).append(" байт, sha256 ")
               .append(sha256(origBytes), 0, 16).append("...\n");

            // 3) refresh the on-device backup with that pristine copy, so restore is always correct
            final String refreshBackup = String.join("\n",
                    "set -e",
                    "cp -f '" + orig.getAbsolutePath() + "' " + BACKUP + "/libmain.so.orig",
                    "chmod 600 " + BACKUP + "/libmain.so.orig",
                    "echo \"backup sha256: $(sha256sum " + BACKUP + "/libmain.so.orig | cut -d' ' -f1)\"");
            log.append(runRoot(refreshBackup)).append('\n');

            // 4) patch in-process; the patcher picks whichever injection strategy this libmain.so supports
            final byte[] src = origBytes;
            ElfPatcher.Result pr;
            try {
                pr = ElfPatcher.patch(src, payloadName, "auto");
            } catch (IOException e) {
                // nothing was written: on failure the patcher never produces a partial file
                res.ok = false;
                res.log = log.append("патч не удался: ").append(e.getMessage()).append('\n')
                        .append("--- разбор файла (пришли скриншот, если снова не выйдет) ---\n")
                        .append(ElfPatcher.describe(src)).append('\n')
                        .append("оригинал взят из base.apk, поэтому файл точно не пропатчен — дело в структуре самой\n")
                        .append("библиотеки; кнопка «Сохранить libmain.so на карту» выложит текущий файл игры").toString();
                return res;
            }
            try (OutputStream os = new FileOutputStream(patched)) {
                os.write(pr.data);
            }
            log.append("патч: ").append(pr.detail).append('\n');

            // 5) install: temp file + mv, never a partially written libmain.so
            final String install = String.join("\n",
                    "set -e",
                    "DIR='" + dir + "'",
                    "am force-stop " + PKG,
                    "sleep 1",
                    // a payload from an earlier deploy has a different random name; remove it so only one stays
                    "OLD=$(cat " + BACKUP + "/payload.name 2>/dev/null)",
                    "[ -n \"$OLD\" ] && [ \"$OLD\" != \"" + payloadName + "\" ] && rm -f \"$DIR/$OLD\"",
                    "cp -f '" + patched.getAbsolutePath() + "' \"$DIR/.lm.new\"",
                    "cp -f '" + payload.getAbsolutePath() + "' \"$DIR/.pl.new\"",
                    "chmod 755 \"$DIR/.lm.new\" \"$DIR/.pl.new\"",
                    "chown system:system \"$DIR/.lm.new\" \"$DIR/.pl.new\" 2>/dev/null || true",
                    "chcon u:object_r:apk_data_file:s0 \"$DIR/.lm.new\" \"$DIR/.pl.new\" 2>/dev/null || true",
                    "mv -f \"$DIR/.pl.new\" \"$DIR/" + payloadName + "\"",
                    "mv -f \"$DIR/.lm.new\" \"$DIR/libmain.so\"",
                    "sync",
                    "echo '" + payloadName + "' > " + BACKUP + "/payload.name",
                    "rm -f '" + orig.getAbsolutePath() + "' '" + patched.getAbsolutePath() + "' '" + apkCopy.getAbsolutePath() + "'",
                    "echo '== device hashes'",
                    "sha256sum \"$DIR/libmain.so\" \"$DIR/" + payloadName + "\"");
            final String instOut = runRoot(install);
            log.append(instOut).append('\n');

            // 4) verify the hashes the device reports against what we computed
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
     * Puts the original libmain.so and the payload back / removes them. With forceStop=false the game keeps running:
     * the rename does not disturb the already mapped files, the on-disk state becomes pristine.
     */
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
