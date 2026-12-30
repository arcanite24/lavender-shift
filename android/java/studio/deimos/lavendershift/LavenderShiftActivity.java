package studio.deimos.lavendershift;

import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.view.Display;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLControllerManager;

/**
 * SDL's activity with the game's folders and arguments (docs/ANDROID.md),
 * aligned with Pinyon Shift's Android Console Shell v2.
 *
 * The files extracted from the player's disc and title update live in
 * game/disc and game/update, and the saves, settings, caches and logs in
 * user, under the first of the app's external files folders (internal
 * storage, then an SD card) that holds game/disc/default.xex. Those folders
 * need no permission and are reachable over adb and MTP.
 *
 * Tooling can set any environment variable with a string extra named
 * env.NAME and add game arguments with a string-array extra named args:
 *
 *   adb shell am start -n studio.deimos.lavendershift/.LavenderShiftActivity \
 *       --esa args --user_data_root=/sdcard/.../test-user
 *
 * A later argument wins, so an args extra overrides the folders below.
 */
public class LavenderShiftActivity extends SDLActivity {
    private static final String TAG = "LavenderShift";
    private static final int REQUEST_GPU_DRIVER_ZIP = 0x4C54;
    /** Extra arguments, one per line, read at every start. */
    static final String ARGUMENTS_FILE = "user/config/android-arguments.txt";
    private File base;
    private File driversDir;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        base = gameBase();
        setDefaultEnvironment("HOME", getFilesDir().getAbsolutePath());
        // Custom GPU drivers (Mesa Turnip), chosen with android_gpu_driver;
        // the runtime copies the chosen one inside the app before loading it.
        driversDir = new File(base, "user/drivers");
        setDefaultEnvironment("REX_ANDROID_DRIVERS_DIR", driversDir.getAbsolutePath());
        // Drivers packaged with the game (Mesa Turnip builds known to work),
        // and the one recommended for this GPU, which android_gpu_driver
        // "auto" (the default) loads.
        installBundledDrivers();
        String adreno = adrenoModel();
        if (adreno != null) {
            setDefaultEnvironment("LAVENDER_SHIFT_ADRENO_MODEL", adreno);
            String recommended = recommendedDriver(adreno);
            if (recommended != null) {
                setDefaultEnvironment("REX_ANDROID_RECOMMENDED_DRIVER", recommended);
            }
        }
        applyPendingMods(base);
        // The build's provenance, packaged as an asset, for logs and crash
        // reports.
        File manifest = new File(getFilesDir(), "lavender_shift_build.json");
        try (InputStream in = getAssets().open("lavender_shift_build.json");
             OutputStream out = new FileOutputStream(manifest)) {
            copy(in, out);
            setEnvironment("LAVENDER_SHIFT_BUILD_MANIFEST", manifest.getAbsolutePath());
        } catch (IOException error) {
            Log.w(TAG, "no build manifest in the package", error);
        }
        Intent intent = getIntent();
        Bundle extras = intent != null ? intent.getExtras() : null;
        if (extras != null) {
            for (String key : extras.keySet()) {
                if (key.startsWith("env.")) {
                    Object value = extras.get(key);
                    if (value != null) {
                        setEnvironment(key.substring(4), value.toString());
                    }
                }
            }
        }
        recordDisplayEnvironment();
        super.onCreate(savedInstanceState);
        // Override SDLActivity.onCreate()'s setWindowStyle(false) so Android
        // never lays opaque status/navigation bar scrims over the 16:9 game.
        SDLActivity.setWindowStyle(true);
        applyImmersiveFullscreen();
        getWindow().getDecorView().post(new Runnable() {
            @Override
            public void run() {
                applyImmersiveFullscreen();
            }
        });
        // A race played on a controller touches nothing, and a screen that
        // times out sends the game to the background. Only while this window
        // shows.
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        // Scripted routes started from the PC: over the lock screen, with the
        // screen on, so a device that slept between runs does not hold the
        // game behind the lock. A launch from the home screen never asks.
        if (getIntent() != null && getIntent().getBooleanExtra("show_when_locked", false)) {
            setShowWhenLocked(true);
            setTurnScreenOn(true);
        }
        // The app icon opens SetupActivity, which imports or copies the game
        // files before starting this activity. Only a direct start (tooling)
        // gets here without them: SDL's activity cannot hand over to another
        // one from onCreate (a second creation in the process exits), so it
        // says where they go instead.
        if (!new File(base, SetupActivity.GAME_FILE).isFile()) {
            Toast.makeText(this, "Lavender Shift: the game files are missing. Open the app from its icon "
                    + "to import or copy them from your PC, or copy them to "
                    + new File(base, "game").getAbsolutePath() + ".", Toast.LENGTH_LONG).show();
        }
    }

    // The first external files folder holding the game, else the first one.
    private File gameBase() {
        File[] folders = getExternalFilesDirs(null);
        File first = null;
        if (folders != null) {
            for (File folder : folders) {
                if (folder == null) continue;
                if (first == null) first = folder;
                if (new File(folder, SetupActivity.GAME_FILE).isFile()) return folder;
            }
        }
        return first != null ? first : getFilesDir();
    }

    // The save sync folder in the app's media folder on internal storage,
    // made when missing; null when there is none.
    @SuppressWarnings("deprecation")
    private File syncFolder() {
        File[] media = getExternalMediaDirs();
        if (media == null || media.length == 0 || media[0] == null) return null;
        File sync = new File(media[0], "sync");
        if (!sync.isDirectory() && !sync.mkdirs()) {
            Log.w(TAG, "Cannot create the save sync folder " + sync);
            return null;
        }
        return sync;
    }

    @Override
    protected void onResume() {
        super.onResume();
        SDLActivity.setWindowStyle(true);
        applyImmersiveFullscreen();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveFullscreen();
            if (mSurface != null) {
                mSurface.requestFocus();
            }
        }
    }

    @SuppressWarnings("deprecation")
    private void applyImmersiveFullscreen() {
        if (getWindow() == null) return;
        getWindow().clearFlags(WindowManager.LayoutParams.FLAG_FORCE_NOT_FULLSCREEN);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        getWindow().setStatusBarColor(Color.TRANSPARENT);
        getWindow().setNavigationBarColor(Color.TRANSPARENT);
        if (Build.VERSION.SDK_INT >= 30) {
            getWindow().setDecorFitsSystemWindows(false);
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
            getWindow().setAttributes(lp);
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        }
    }

    // Native logging survives ROMs which silence logcat. This is a launch
    // snapshot, not a measurement of the panel's HDR output.
    private void recordDisplayEnvironment() {
        Display display = getDisplay();
        if (display == null) return;
        Display.Mode mode = display.getMode();
        setEnvironment("REX_ANDROID_DISPLAY_DIAGNOSTICS", String.format(Locale.ROOT,
                "%s / Android %s; display=%d mode=%d %dx%d@%.2f rotation=%d; "
                        + "brightness=%d brightness_mode=%d window_brightness=%.3f color_mode=%d",
                Build.MODEL, Build.VERSION.RELEASE, display.getDisplayId(), mode.getModeId(),
                mode.getPhysicalWidth(), mode.getPhysicalHeight(), mode.getRefreshRate(),
                display.getRotation(),
                Settings.System.getInt(getContentResolver(), Settings.System.SCREEN_BRIGHTNESS, -1),
                Settings.System.getInt(getContentResolver(), Settings.System.SCREEN_BRIGHTNESS_MODE, -1),
                getWindow().getAttributes().screenBrightness, getWindow().getColorMode()));
    }

    // Clamp joystick motion events directly through SDLControllerManager so Android
    // handhelds never double-deliver or clip analog stick axes.
    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if ((event.getSource() & InputDevice.SOURCE_CLASS_JOYSTICK) != 0
                && event.getActionMasked() == MotionEvent.ACTION_MOVE) {
            if (SDLControllerManager.handleJoystickMotionEvent(event)) {
                return true;
            }
        }
        return super.dispatchGenericMotionEvent(event);
    }

    // The C++ runtime first, then the ReXGlue runtime, which holds SDL and
    // registers its Java natives when loaded, then the game (libmain.so),
    // whose SDL_main SDL calls.
    @Override
    protected String[] getLibraries() {
        return new String[] {"c++_shared", "rexruntime", "main"};
    }

    // The native libraries are built for ARMv8.2-A: an older core would crash
    // on the first LSE atomic. SDL shows a link error from here as a dialog.
    @Override
    public void loadLibraries() {
        if (!cpuHasFeatures("atomics", "asimdrdm")) {
            throw new UnsatisfiedLinkError("Lavender Shift needs an ARMv8.2 CPU "
                    + "(Cortex-A55, Cortex-A75 or newer); this device's CPU is older.");
        }
        super.loadLibraries();
    }

    private static boolean cpuHasFeatures(String... features) {
        try (BufferedReader reader = new BufferedReader(new FileReader("/proc/cpuinfo"))) {
            for (String line; (line = reader.readLine()) != null; ) {
                if (!line.startsWith("Features")) continue;
                List<String> listed = java.util.Arrays.asList(
                        line.substring(line.indexOf(':') + 1).trim().split("\\s+"));
                for (String feature : features) {
                    if (!listed.contains(feature)) return false;
                }
                return true;
            }
        } catch (IOException ignored) {
            // Unreadable: let the libraries load.
        }
        return true;
    }

    // The folders and the flags tools/launch.ps1 passes on Windows, then the
    // lines of user/config/android-arguments.txt, then the intent's args.
    @Override
    protected String[] getArguments() {
        List<String> arguments = new ArrayList<>();
        arguments.add("--game_data_root=" + new File(base, "game/disc").getAbsolutePath());
        arguments.add("--update_data_root=" + new File(base, "game/update").getAbsolutePath());
        arguments.add("--user_data_root=" + new File(base, "user").getAbsolutePath());
        // On Windows the log sits beside the executable; the package's
        // folder is read-only here.
        arguments.add("--log_file=" + new File(base, "user/logs/runtime.log").getAbsolutePath());
        arguments.add("--xex_apply_patches=true");
        arguments.add("--gpu_backend=vulkan");
        arguments.add("--xam_xstudio_request_unsupported=true");
        arguments.add("--gpu_read_pointer_publish_dwords=1024");
        // Save sync (docs/SAVE_SYNC.md): Android/media/<package>/sync, unlike
        // the files folder under Android/data, is open to a sync app with
        // all-files access (Syncthing-Fork), so pointing one at it shares the
        // save. A --lavender_sync_folder= line in the arguments file
        // overrides it (an empty value turns sync off).
        File sync = syncFolder();
        if (sync != null) arguments.add("--lavender_sync_folder=" + sync.getAbsolutePath());
        arguments.add("--lavender_device_name=" + Build.MODEL);
        File file = new File(base, ARGUMENTS_FILE);
        if (file.isFile()) {
            try (BufferedReader reader = new BufferedReader(new FileReader(file))) {
                for (String line; (line = reader.readLine()) != null; ) {
                    if (line.trim().startsWith("--")) arguments.add(line.trim());
                }
            } catch (IOException error) {
                Log.w(TAG, "launch arguments not read", error);
            }
        }
        Intent intent = getIntent();
        String[] given = intent != null ? intent.getStringArrayExtra("args") : null;
        if (given != null) Collections.addAll(arguments, given);
        return lastOfEach(arguments).toArray(new String[0]);
    }

    // The game's parser rejects an option given twice and then applies none
    // of them, so a later --name=value replaces an earlier one here.
    static List<String> lastOfEach(List<String> arguments) {
        java.util.LinkedHashMap<String, String> byName = new java.util.LinkedHashMap<>();
        List<String> others = new ArrayList<>();
        for (String argument : arguments) {
            int equals = argument.indexOf('=');
            if (!argument.startsWith("--") || equals < 0) {
                others.add(argument);
                continue;
            }
            String name = argument.substring(0, equals);
            byName.remove(name);
            byName.put(name, argument);
        }
        List<String> result = new ArrayList<>(byName.values());
        result.addAll(others);
        return result;
    }

    // enabled_mods from a mod set copied before the game had written its
    // settings file; the game reads the list at start.
    private static void applyPendingMods(File base) {
        File pending = new File(base, SetupActivity.PENDING_MODS_FILE);
        File config = new File(base, SetupActivity.SETTINGS_FILE);
        if (!pending.isFile() || !config.isFile()) return;
        try (BufferedReader reader = new BufferedReader(new FileReader(pending))) {
            String mods = reader.readLine();
            SetupActivity.applyEnabledMods(config, mods != null ? mods.trim() : "");
            if (!pending.delete()) Log.w(TAG, "pending mods not removed");
        } catch (IOException error) {
            Log.w(TAG, "pending mods not applied", error);
        }
    }

    // The Adreno GPU's model number ("740"), from the kernel driver, or from
    // the SoC where that is not readable; null when not an Adreno.
    private static String adrenoModel() {
        try (BufferedReader reader = new BufferedReader(
                new FileReader("/sys/class/kgsl/kgsl-3d0/gpu_model"))) {
            String line = reader.readLine();
            Matcher match = line != null ? Pattern.compile("Adreno(\\d{3})").matcher(line) : null;
            if (match != null && match.find()) {
                return match.group(1);
            }
        } catch (IOException ignored) {
            // Not readable here: the SoC below.
        }
        if (Build.VERSION.SDK_INT >= 31) {
            switch (Build.SOC_MODEL) {
                case "SM8450": case "SM8475": return "730";
                case "SM8550": case "QCS8550": return "740";
                case "SM8635": return "735";
                case "SM8650": return "750";
                case "SM7475": return "725";
                case "SM7550": return "720";
                case "SM7675": return "732";
                case "SM8750": return "830";
                default: break;
            }
        }
        return null;
    }

    // Adreno 7xx and 8xx: bundled Mesa 27 Turnip Shift v1 (SDK 35, Vulkan 1.4,
    // VK_KHR_fragment_shading_rate, fast-locking PROFILED autotuner). On AYN
    // Thor (Qualcomm 0676.53 firmware), bundled Turnip can wedge the GPU until
    // reboot, so keep the system Vulkan driver there.
    private static String recommendedDriver(String adreno) {
        if (Build.MODEL != null && Build.MODEL.toLowerCase(Locale.ROOT).contains("thor")) {
            return null;
        }
        return adreno.startsWith("7") || adreno.startsWith("8") ? "turnip-shift-v1" : null;
    }

    // Copies each driver folder under the package's assets/drivers into
    // user/drivers, where a file is missing or differs in size.
    private void installBundledDrivers() {
        try {
            String[] names = getAssets().list("drivers");
            if (names == null) return;
            for (String name : names) {
                String[] files = getAssets().list("drivers/" + name);
                if (files == null || files.length == 0) continue;
                File folder = new File(driversDir, name);
                folder.mkdirs();
                for (String file : files) {
                    File target = new File(folder, file);
                    long size;
                    try (InputStream in = getAssets().open("drivers/" + name + "/" + file)) {
                        size = 0;
                        byte[] buffer = new byte[65536];
                        for (int read; (read = in.read(buffer)) > 0; ) size += read;
                    }
                    if (target.length() == size) continue;
                    try (InputStream in = getAssets().open("drivers/" + name + "/" + file);
                         OutputStream out = new FileOutputStream(target)) {
                        copy(in, out);
                    }
                    Log.i(TAG, "bundled GPU driver " + name + ": " + file + " installed");
                }
            }
        } catch (IOException error) {
            Log.w(TAG, "bundled GPU drivers not installed", error);
        }
    }

    private static void copy(InputStream in, OutputStream out) throws IOException {
        byte[] buffer = new byte[65536];
        for (int read; (read = in.read(buffer)) > 0; ) {
            out.write(buffer, 0, read);
        }
    }

    // SETTINGS > RETURN TO LAUNCHER: opens the unified SetupActivity launcher in
    // the same app task and ends the :game process cleanly so the next Play
    // starts with a fresh Vulkan/ReXGlue runtime and picks up any updated files.
    public void returnToLauncher() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent launcher = new Intent(LavenderShiftActivity.this, SetupActivity.class);
                launcher.setAction(SetupActivity.SETUP_ACTION);
                launcher.putExtra("setup", true);
                launcher.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP);
                startActivity(launcher);
                finish();
                getWindow().getDecorView().postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        android.os.Process.killProcess(android.os.Process.myPid());
                    }
                }, 250);
            }
        });
    }

    // SETTINGS > EXIT APP: closes the game cleanly and removes the task from Recents.
    public void exitApp() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                finishAndRemoveTask();
                getWindow().getDecorView().postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        android.os.Process.killProcess(android.os.Process.myPid());
                    }
                }, 250);
            }
        });
    }

    // SETTINGS > GRAPHICS > IMPORT DRIVER (.ZIP): the system document picker,
    // then the chosen adrenotools package unpacked into user/drivers.
    // Called from the game's native thread.
    public void importGpuDriver() {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/zip",
                        "application/x-zip-compressed", "application/octet-stream"});
                try {
                    startActivityForResult(intent, REQUEST_GPU_DRIVER_ZIP);
                } catch (Exception error) {
                    Log.e(TAG, "no document picker", error);
                    toast("No file picker available on this device");
                }
            }
        });
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode != REQUEST_GPU_DRIVER_ZIP) {
            super.onActivityResult(requestCode, resultCode, data);
            return;
        }
        if (resultCode != RESULT_OK || data == null || data.getData() == null) {
            return;
        }
        final Uri uri = data.getData();
        new Thread(new Runnable() {
            @Override
            public void run() {
                String result;
                try {
                    result = "GPU driver " + unpackDriver(uri)
                            + " imported: choose it in SETTINGS > GRAPHICS > GPU DRIVER and restart";
                } catch (IOException error) {
                    Log.e(TAG, "GPU driver import failed", error);
                    result = "GPU driver not imported: " + error.getMessage();
                }
                toast(result);
            }
        }, "GpuDriverImport").start();
    }

    // Unpacks an adrenotools driver zip (meta.json and the driver .so, the
    // files at any depth) into user/drivers/<the zip's name>.
    private String unpackDriver(Uri uri) throws IOException {
        String display = "driver";
        try (Cursor cursor = getContentResolver().query(uri,
                new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (cursor != null && cursor.moveToFirst() && !cursor.isNull(0)) {
                display = cursor.getString(0);
            }
        }
        String name = display.replaceAll("(?i)\\.zip$", "")
                .replaceAll("[^A-Za-z0-9._-]+", "-").toLowerCase(Locale.ROOT);
        if (name.isEmpty() || name.startsWith(".")) name = "driver";
        File folder = new File(driversDir, name);
        File staging = new File(driversDir, "." + name + ".importing");
        deleteTree(staging);
        staging.mkdirs();
        boolean library = false;
        try (InputStream in = getContentResolver().openInputStream(uri);
             ZipInputStream zip = new ZipInputStream(in)) {
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                if (entry.isDirectory()) continue;
                String file = new File(entry.getName()).getName();
                if (file.isEmpty() || file.startsWith(".")) continue;
                library |= file.endsWith(".so");
                try (OutputStream out = new FileOutputStream(new File(staging, file))) {
                    copy(zip, out);
                }
            }
        }
        if (!library) {
            deleteTree(staging);
            throw new IOException("the zip holds no driver library (.so)");
        }
        deleteTree(folder);
        if (!staging.renameTo(folder)) {
            throw new IOException("cannot create " + folder);
        }
        return name;
    }

    private static void deleteTree(File file) {
        File[] children = file.listFiles();
        if (children != null) {
            for (File child : children) deleteTree(child);
        }
        file.delete();
    }

    private void toast(final String text) {
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                Toast.makeText(LavenderShiftActivity.this, text, Toast.LENGTH_LONG).show();
            }
        });
    }

    private static void setDefaultEnvironment(String name, String value) {
        if (Os.getenv(name) == null) {
            setEnvironment(name, value);
        }
    }

    private static void setEnvironment(String name, String value) {
        try {
            Os.setenv(name, value, true);
        } catch (ErrnoException error) {
            Log.e(TAG, "setenv " + name + " failed", error);
        }
    }
}
