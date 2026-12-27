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
            final int uid = android.os.Process.myUid();

            // 1) copy the game's libmain.so into our cache (root can write there, the app can read it)
            final String prep = String.join("\n",
                    "set -e",
                    "PKG=" + PKG,
                    "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                    "DIR=\"${APK%/base.apk}/lib/arm64\"",
                    "[ -f \"$DIR/libmain.so\" ] || { echo 'ERR: нет libmain.so'; exit 1; }",
                    "mkdir -p " + BACKUP,
                    // Always patch a pristine copy: after a first deploy the file on disk is *patched*, and patching it
                    // again would fail (DT_RELACOUNT is already spent) or, worse, compile a second stub into it. The
                    // backup made by the first deploy is the original.
                    "if [ -f " + BACKUP + "/libmain.so.orig ]; then",
                    "  cp -f " + BACKUP + "/libmain.so.orig '" + orig.getAbsolutePath() + "';",
                    "  echo 'источник: бэкап оригинала';",
                    "else",
                    "  cp -p \"$DIR/libmain.so\" " + BACKUP + "/libmain.so.orig;",
                    "  cp -f \"$DIR/libmain.so\" '" + orig.getAbsolutePath() + "';",
                    "  echo 'источник: файл игры (первый деплой)';",
                    "fi",
                    "chmod 644 '" + orig.getAbsolutePath() + "'",
                    "chown " + uid + ":" + uid + " '" + orig.getAbsolutePath() + "'",
                    "echo \"DIR=$DIR\"",
                    "echo \"UNITY_SIZE=$(stat -c %s \"$DIR/libunity.so\" 2>/dev/null || echo 0)\"");
            final String prepOut = runRoot(prep);
            log.append(prepOut).append('\n');
            String dir = null;
            for (String line : prepOut.split("\n")) {
                if (line.startsWith("DIR=")) dir = line.substring(4).trim();
            }
            if (dir == null || !orig.isFile()) {
                res.ok = false;
                res.log = log.append("не удалось прочитать libmain.so (root?)").toString();
                return res;
            }

            // 2) patch in-process; the patcher picks whichever injection strategy this libmain.so supports
            final byte[] src = readAll(orig);
            ElfPatcher.Result pr;
            try {
                pr = ElfPatcher.patch(src, payloadName, "auto");
            } catch (IOException e) {
                // nothing was written: on failure the patcher never produces a partial file
                res.ok = false;
                res.log = log.append("патч не удался: ").append(e.getMessage()).append('\n')
                        .append("--- разбор файла (пришли скриншот, если снова не выйдет) ---\n")
                        .append(ElfPatcher.describe(src)).append('\n')
                        .append("файл для диагностики: сохрани кнопкой «Сохранить libmain.so на карту»").toString();
                return res;
            }
            try (OutputStream os = new FileOutputStream(patched)) {
                os.write(pr.data);
            }
            log.append("патч: ").append(pr.detail).append('\n');

            // 3) install: temp file + mv, never a partially written libmain.so
            final String install = String.join("\n",
                    "set -e",
                    "DIR='" + dir + "'",
                    "am force-stop " + PKG,
                    "sleep 1",
                    "cp -f '" + patched.getAbsolutePath() + "' \"$DIR/.lm.new\"",
                    "cp -f '" + payload.getAbsolutePath() + "' \"$DIR/.pl.new\"",
                    "chmod 755 \"$DIR/.lm.new\" \"$DIR/.pl.new\"",
                    "chown system:system \"$DIR/.lm.new\" \"$DIR/.pl.new\" 2>/dev/null || true",
                    "chcon u:object_r:apk_data_file:s0 \"$DIR/.lm.new\" \"$DIR/.pl.new\" 2>/dev/null || true",
                    "mv -f \"$DIR/.pl.new\" \"$DIR/" + payloadName + "\"",
                    "mv -f \"$DIR/.lm.new\" \"$DIR/libmain.so\"",
                    "sync",
                    "echo '" + payloadName + "' > " + BACKUP + "/payload.name",
                    "rm -f '" + orig.getAbsolutePath() + "' '" + patched.getAbsolutePath() + "'",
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
    static String cleanup(boolean forceStop) {
        final String script = String.join("\n",
                "PKG=" + PKG,
                "APK=$(pm path $PKG | head -n 1 | sed 's/^package://' | tr -d '\\r')",
                "DIR=\"${APK%/base.apk}/lib/arm64\"",
                "BK=" + BACKUP,
                "[ -f \"$BK/libmain.so.orig\" ] || { echo 'ERR: нет бэкапа'; exit 1; }",
                forceStop ? "am force-stop $PKG; sleep 1" : "true",
                "NAME=$(cat \"$BK/payload.name\" 2>/dev/null)",
                "cp -f \"$BK/libmain.so.orig\" \"$DIR/.lm.new\"",
                "chmod 755 \"$DIR/.lm.new\"",
                "chown system:system \"$DIR/.lm.new\" 2>/dev/null || true",
                "chcon u:object_r:apk_data_file:s0 \"$DIR/.lm.new\" 2>/dev/null || true",
                "mv -f \"$DIR/.lm.new\" \"$DIR/libmain.so\"",
                "[ -n \"$NAME\" ] && rm -f \"$DIR/$NAME\"",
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
            final ByteArrayOutputStream buf = new ByteArrayOutputStream((int) Math.max(1, f.length()));
            final byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) buf.write(b, 0, n);
            return buf.toByteArray();
        }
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
