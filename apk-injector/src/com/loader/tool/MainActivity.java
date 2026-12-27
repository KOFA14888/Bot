package com.loader.tool;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.method.ScrollingMovementMethod;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/**
 * Minimal UI: four actions and one log pane. Everything that needs root happens inside a single {@code su} session,
 * so the app works with a temporary root and never leaves a su process behind.
 *
 * <p>The UI is built in code on purpose: the APK then needs no resource compilation beyond the manifest, which keeps
 * the CI build to aapt2 + javac + d8 + apksigner with no Gradle and no network.
 */
public final class MainActivity extends Activity {

    private static final int CLEANUP_DELAY_SEC = 20;

    private TextView out;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private boolean busy;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        final LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        final int pad = (int) (16 * getResources().getDisplayMetrics().density);
        root.setPadding(pad, pad, pad, pad);
        root.setBackgroundColor(Color.rgb(12, 16, 22));

        final TextView title = new TextView(this);
        title.setText("Loader — установка мода (нужен root)");
        title.setTextColor(Color.rgb(235, 245, 255));
        title.setTextSize(17f);
        root.addView(title);

        final CheckBox cleanup = new CheckBox(this);
        cleanup.setText("Вернуть оригинальный libmain.so через " + CLEANUP_DELAY_SEC + " с после запуска");
        cleanup.setTextColor(Color.rgb(160, 190, 215));
        cleanup.setChecked(true);
        root.addView(cleanup);

        root.addView(button("Проверить устройство", v -> run(() -> Deployer.probe())));
        root.addView(button("Сохранить libmain.so на карту", v -> run(Deployer::dumpLibmain)));
        root.addView(button("Забрать отчёт мода (Download)", v -> run(Deployer::fetchReport)));

        root.addView(button("Установить мод", v -> run(() -> {
            final String payloadName = Deployer.randomPayloadName();
            final Deployer.DeployResult r = Deployer.deploy(this, payloadName, cleanup.isChecked() ? CLEANUP_DELAY_SEC : 0);
            final String text = r.log;
            ui.post(() -> append(text));
            if (!r.ok) return "установка не удалась";
            Deployer.launchGame();
            if (cleanup.isChecked()) {
                // Same trick as deploy_adb.py --cleanup-after: the running process keeps both libraries mapped, so
                // the on-disk state can be restored while the mod stays active.
                ui.postDelayed(() -> new Thread(() -> append(Deployer.cleanup(MainActivity.this, false))).start(), CLEANUP_DELAY_SEC * 1000L);
                return "мод установлен (" + payloadName + "), игра запускается; через " + CLEANUP_DELAY_SEC
                        + " с файлы на диске вернутся к оригиналу";
            }
            return "мод установлен (" + payloadName + "), игра запускается";
        })));

        root.addView(button("Восстановить оригинал", v -> run(() -> Deployer.cleanup(v.getContext(), true))));
        root.addView(button("Снять следы (игра работает)", v -> run(() -> Deployer.cleanup(v.getContext(), false))));

        final ScrollView scroll = new ScrollView(this);
        out = new TextView(this);
        out.setTextColor(Color.rgb(180, 220, 190));
        out.setTypeface(Typeface.MONOSPACE);
        out.setTextSize(12f);
        out.setMovementMethod(new ScrollingMovementMethod());
        out.setText("Готово. Начни с «Проверить устройство».\n");
        scroll.addView(out);
        root.addView(scroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        setContentView(root);
    }

    private interface Action {
        String run() throws Exception;
    }

    private Button button(String label, android.view.View.OnClickListener l) {
        final Button b = new Button(this);
        b.setText(label);
        b.setOnClickListener(l);
        return b;
    }

    private void run(Action action) {
        if (busy) {
            append("--- уже выполняется\n");
            return;
        }
        busy = true;
        append("\n>>> " + Thread.currentThread().getName() + "\n");
        new Thread(() -> {
            String result;
            try {
                result = action.run();
            } catch (Exception e) {
                result = "ошибка: " + e;
            }
            final String text = result;
            ui.post(() -> {
                busy = false;
                append(text + "\n");
            });
        }, "loader-work").start();
    }

    private void append(String text) {
        out.append(text + "\n");
    }
}
