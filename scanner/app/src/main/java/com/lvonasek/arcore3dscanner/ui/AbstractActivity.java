package com.lvonasek.arcore3dscanner.ui;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.res.Resources;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.os.Parcelable;
import android.preference.PreferenceManager;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;

import com.lvonasek.arcore3dscanner.BuildConfig;
import com.lvonasek.arcore3dscanner.main.Exporter;
import com.lvonasek.utils.Compass;
import com.lvonasek.utils.Compatibility;
import com.lvonasek.utils.IO;

import java.io.BufferedReader;
import java.io.File;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicBoolean;

public abstract class AbstractActivity extends Activity {
  protected static final String DELETE_POSTFIX = ".#$%";
  protected static final String FILE_KEY = "FILE2OPEN";
  protected static final String TEMP_DIRECTORY = "dataset";
  protected static final String URL_KEY = "URL2OPEN";

  private static final String NEW_MODEL_DIRECTORY = "/3D Live Scanner/";
  private static final String OLD_MODEL_DIRECTORY = "/Models/";
  private static final int PERMISSIONS_CODE = 1987;
  public static final String TAG = "arcore_app";

  private Compass mCompass;
  protected Runnable onPermissionFail = null;
  protected Runnable onPermissionSuccess = null;
  private static final ArrayList<File> toDelete = new ArrayList<>();
  private static final AtomicBoolean migrationActive = new AtomicBoolean(false);
  private static final AtomicBoolean restartApp = new AtomicBoolean(false);
  /** Application context, for the app-specific dataset directory (see getTempPath). */
  private static Context sAppContext;
  private static String sDatasetMode;
  private static String sDebugFailures;

  @Override
  protected void onCreate(Bundle savedInstanceState) {
    super.onCreate(savedInstanceState);
    setAppContext(this);
    getDebugFailures();
  }

  public static void setAppContext(Context context) {
    if ((sAppContext == null) && (context != null))
      sAppContext = context.getApplicationContext();
  }

  public float convertDpToPx(float dp) {
    return dp * ((float) getResources().getDisplayMetrics().densityDpi / DisplayMetrics.DENSITY_DEFAULT);
  }

  public float convertPxToDp(float px) {
    return px / ((float) getResources().getDisplayMetrics().densityDpi / DisplayMetrics.DENSITY_DEFAULT);
  }

  public static void deleteOnBackground(File file) {
    synchronized (toDelete) {

      //add file into queue
      boolean start = toDelete.isEmpty();
      toDelete.add(file);

      //start background thread
      if (start) {
        new Thread(() -> {
          while (true) {

            //get next file
            File f;
            synchronized (toDelete) {
              if (toDelete.isEmpty()) {
                return;
              }
              f = toDelete.get(0);
              toDelete.remove(0);
            }

            //delete file
            IO.deleteRecursive(f);
          }
        }).start();
      }
    }
  }

  public static void deleteRecursive(File file) {
    for (int i = 0; i < 50; i++) {
      File finalFile = new File(file.getAbsolutePath() + DELETE_POSTFIX + i);
      if (file.renameTo(finalFile)) {
        deleteOnBackground(finalFile);
        return;
      }
    }
    IO.deleteRecursive(file);
  }

  public int getNavigationBarHeight() {
    Resources resources = getResources();
    int resourceId = resources.getIdentifier("navigation_bar_height", "dimen", "android");
    if (resourceId > 0) {
      return resources.getDimensionPixelSize(resourceId);
    }
    return 0;
  }

  public int getStatusBarHeight() {
    int result = 0;
    int resourceId = getResources().getIdentifier("status_bar_height", "dimen", "android");
    if (resourceId > 0) {
      result = getResources().getDimensionPixelSize(resourceId);
    }
    return result;
  }

  public abstract int getNavigationBarColor();

  public abstract int getStatusBarColor();

  public static int getBackend(Activity context)
  {
    return Compatibility.shouldUseHuawei(context) ? 1 : 0;
  }

  public static float getResolution(Context context)
  {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    String value = pref.getString(context.getString(com.lvonasek.arcore3dscanner.R.string.pref_resolution), "0.04");
    if (value.compareTo("0") == 0) value = "0.04";
    return Float.parseFloat(value);
  }

  public static boolean isCameraFeedOn(Context context) {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    return pref.getBoolean(context.getString(com.lvonasek.arcore3dscanner.R.string.pref_camera), false);
  }

  public static boolean isFaceModeOn(Context context)
  {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    return pref.getString(context.getString(com.lvonasek.arcore3dscanner.R.string.pref_mode), "realtime").compareTo("face") == 0;
  }

  public static boolean isProVersion(Context context) {
    return true;
  }

  public static boolean isPostProcessLaterOn(Context context) {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    boolean later = pref.getBoolean(context.getString(com.lvonasek.arcore3dscanner.R.string.pref_later), false);
    String mode = pref.getString(context.getString(com.lvonasek.arcore3dscanner.R.string.pref_mode), "realtime");
    return later || (mode.compareTo("dataset") == 0);
  }

  public static boolean isTofOn(Activity activity)
  {
    boolean supported = isTofSupported(activity);
    String key = activity.getString(com.lvonasek.arcore3dscanner.R.string.pref_depth);
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(activity);
    return pref.getBoolean(key, supported) && supported;
  }

  public static boolean isTofSupported(Activity activity)
  {
    switch (getBackend(activity)) {
      case 0:
        return Compatibility.isGoogleToFSupported(activity);
      case 1:
        return Compatibility.isHuaweiToFSupported(activity);
      default:
        return false;
    }
  }

  public static ArrayList<String> listFiles(File file) {
    ArrayList<String> output = new ArrayList<>();
    File[] files = file.listFiles();
    if (files != null) {
      for (File f : files) {
        if (!f.getAbsolutePath().contains(DELETE_POSTFIX)) {
          output.add(f.getAbsolutePath());
        } else {
          deleteOnBackground(f);
        }
      }
    }
    return output;
  }

  public static void openURL(Activity context, String url) {

    //get apps capable of opening URL
    Intent intent = new Intent(Intent.ACTION_VIEW);
    intent.setData(Uri.parse(url));
    List<Intent> targetedShareIntents = new ArrayList<>();
    for (ResolveInfo info : context.getPackageManager().queryIntentActivities(intent, 0)) {
      Intent targetedShare = new Intent(Intent.ACTION_VIEW);
      targetedShare.setData(Uri.parse(url));
      if (!info.activityInfo.packageName.equalsIgnoreCase(context.getPackageName())) {
        targetedShare.setPackage(info.activityInfo.packageName);
        targetedShareIntents.add(targetedShare);
      }
    }

    //show chooser
    if (!targetedShareIntents.isEmpty()) {
      Intent chooserIntent = Intent.createChooser(targetedShareIntents.remove(0), url);
      chooserIntent.putExtra(Intent.EXTRA_INITIAL_INTENTS, targetedShareIntents.toArray(new Parcelable[0]));
      context.startActivity(chooserIntent);
    }
  }

  public static void setOrientation(boolean portrait, Activity activity) {
    int value = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
    if (!portrait)
      value = ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE;
    activity.setRequestedOrientation(value);
  }

  @Override
  protected void onPause() {
    mCompass.onPause();
    super.onPause();
  }

  @Override
  protected void onResume() {
    super.onResume();
    setWindow(getStatusBarColor(), getNavigationBarColor());
    setOrientation(true, this);

    mCompass = new Compass(this);
    mCompass.onResume();
  }

  public void setWindow(int statusBarColor, int navigationBarColor) {
    int lFlags = getWindow().getDecorView().getSystemUiVisibility();
    getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    getWindow().setStatusBarColor(statusBarColor);
    getWindow().setNavigationBarColor(navigationBarColor);
    if (Color.red(navigationBarColor) > 128)
      getWindow().getDecorView().setSystemUiVisibility(lFlags | View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
    else
      getWindow().getDecorView().setSystemUiVisibility(lFlags & ~View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR);
  }

  @Override
  public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
    if (requestCode == PERMISSIONS_CODE) {
      for (int r : grantResults) {
        if (r != PackageManager.PERMISSION_GRANTED) {
          if (onPermissionFail != null) {
            onPermissionFail.run();
          }
          onPermissionFail = null;
          onPermissionSuccess = null;
          return;
        }
      }
      if (onPermissionSuccess != null) {
        onPermissionSuccess.run();
      }
      onPermissionSuccess = null;
      onPermissionFail = null;
    }
    else
    {
      super.onRequestPermissionsResult(requestCode, permissions, grantResults);
    }
  }

  protected void askForPermissions(String[] permissions) {
    boolean ok = true;
    for (String s : permissions)
      if (checkSelfPermission(s) != PackageManager.PERMISSION_GRANTED)
        ok = false;

    if (!ok)
      requestPermissions(permissions, PERMISSIONS_CODE);
    else
      onRequestPermissionsResult(PERMISSIONS_CODE, null, new int[]{PackageManager.PERMISSION_GRANTED});
  }

  public static File getModel(File folder) {
    ArrayList<String> files = AbstractActivity.listFiles(folder);
    if (folder.getAbsolutePath().endsWith(Exporter.EXT_OBJ)) {
      for (String s : files) {
        File f = new File(s);
        if (f.getAbsolutePath().toLowerCase().endsWith(Exporter.EXT_OBJ))
          return f;
      }
      return folder;
    }
    if (folder.getAbsolutePath().endsWith(Exporter.EXT_PLY)) {
      for (String s : files) {
        File f = new File(s);
        if (f.getAbsolutePath().toLowerCase().endsWith(Exporter.EXT_PLY))
          return f;
        return folder;
      }
    }
    return null;
  }

  public static String getPath(boolean migrate) {
    String olddir = Environment.getExternalStorageDirectory().getPath() + OLD_MODEL_DIRECTORY;
    String newdir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOCUMENTS).getPath() + OLD_MODEL_DIRECTORY;
    String dir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOCUMENTS).getPath() + NEW_MODEL_DIRECTORY;

    if (new File(dir).mkdir())
      Log.d(TAG, "Directory " + dir + " created");
    try {
      if (new File(new File(dir), ".nomedia").createNewFile())
        Log.d(TAG, ".nomedia in  " + dir + " created");
    } catch (Exception e) {
      e.printStackTrace();
    }

    if (migrate) {
      synchronized (migrationActive) {
        migrationActive.set(true);
      }
      migrate(olddir, dir);
      migrate(newdir, dir);
      synchronized (migrationActive) {
        migrationActive.set(false);
        if (restartApp.get()) {
          System.exit(0);
        }
      }
    }
    return dir;
  }

  /**
   * The live scan dataset (per-frame JPEG, pose, point cloud, mesh preview and .tms
   * files, plus the model written when a scan is saved).
   *
   * It lives in app-specific storage, not in Documents/3D Live Scanner: on Android 11+
   * every file created in shared storage goes through the FUSE daemon and cost about
   * 25 ms on the S20 FE, which limited the live fusion rate (docs/TESTING.md, step 4).
   * Finished models are still moved to Documents/3D Live Scanner (Exporter.export,
   * IO.move), so users find them where they always were.
   *
   * debug.scanner.dataset (read once per process) picks the location for measurements:
   * "external" (default, getExternalFilesDir: readable over USB with adb pull),
   * "files" (getFilesDir) or "documents" (the old location).
   */
  public static File getTempPath() {
    File dir = new File(getDatasetRoot(), TEMP_DIRECTORY);
    if (dir.mkdirs())
      Log.d(TAG, "Directory " + dir + " created");
    return dir;
  }

  /** The dataset directory of app versions before step 4 (in Documents). */
  public static File getLegacyTempPath() {
    return new File(getPath(false), TEMP_DIRECTORY);
  }

  /** True for the live dataset directory, now or in an older app version. */
  public static boolean isTempPath(File file) {
    String path = file.getAbsolutePath();
    return (path.compareTo(getTempPath().getAbsolutePath()) == 0) ||
           (path.compareTo(getLegacyTempPath().getAbsolutePath()) == 0);
  }

  private static File getDatasetRoot() {
    String mode = getDatasetMode();
    Context context = sAppContext;
    if ((context == null) || mode.equals("documents"))
      return new File(getPath(false));
    if (mode.equals("files"))
      return context.getFilesDir();
    File external = context.getExternalFilesDir(null);
    return external != null ? external : context.getFilesDir();
  }

  private static synchronized String getDatasetMode() {
    if (sDatasetMode == null) {
      String value = getSystemProperty("debug.scanner.dataset");
      sDatasetMode = (value.equals("files") || value.equals("documents")) ? value : "external";
      Log.i(TAG, "Live dataset in " + sDatasetMode + " storage");
    }
    return sDatasetMode;
  }

  /** An Android system property ("" if unset or unreadable), through the getprop tool. */
  public static String getSystemProperty(String name) {
    try {
      Process process = Runtime.getRuntime().exec(new String[] {"getprop", name});
      String value;
      try (BufferedReader reader = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
        value = reader.readLine();
      }
      process.waitFor();
      return value == null ? "" : value.trim();
    } catch (Exception e) {
      Log.w(TAG, name + " not readable", e);
      return "";
    }
  }

  /**
   * Debug builds only: failures to force for recovery tests, from
   * setprop debug.scanner.fail texturize,move,documents (read once per process).
   * "texturize": native texturing fails; "move": IO.move fails after half of a copy;
   * "documents": the write check of Documents/3D Live Scanner fails.
   */
  public static synchronized String getDebugFailures() {
    if (sDebugFailures == null) {
      sDebugFailures = BuildConfig.DEBUG ? getSystemProperty("debug.scanner.fail") : "";
      IO.failMovesForTest = sDebugFailures.contains("move");
      Exporter.killDuringExportForTest = sDebugFailures.contains("killexport");
      if (!sDebugFailures.isEmpty())
        Log.w(TAG, "debug.scanner.fail: " + sDebugFailures);
    }
    return sDebugFailures;
  }

  public static boolean isDebugFailure(String what) {
    return getDebugFailures().contains(what);
  }

  /**
   * Whether new files can be written in Documents/3D Live Scanner. The live dataset is in
   * app-specific storage, so the scan itself would work; but the model has to end up in
   * Documents, and a folder there created by another install is not writable (scoped
   * storage). Checked before a scan starts, as the old dataset location did implicitly.
   */
  public static boolean isDocumentsWritable() {
    if (isDebugFailure("documents")) {
      Log.w(TAG, "debug.scanner.fail documents: Documents treated as not writable");
      return false;
    }
    File probe = new File(getPath(false), ".write_test");
    try (java.io.FileOutputStream out = new java.io.FileOutputStream(probe)) {
      out.write(0);
    } catch (Exception e) {
      Log.e(TAG, "Documents not writable: " + e);
      return false;
    }
    return probe.delete() || true;
  }

  private static final String UNSAVED_PREFIX = "unsaved_";
  private static final String UNSAVED_MARKER = ".unsaved";

  /**
   * Keeps a live dataset whose model (or the dataset itself) could not be saved to
   * Documents: it gets a marker and is renamed to unsaved_<time> next to the live dataset
   * (same mount, so the rename cannot half-fail), where the next scan does not delete it.
   * FileManager saves it again (saveUnsavedScan). `what` is "model:<file name>" (the model
   * in that directory), "modeldataset:<file name>" (the model, then the rest as a dataset:
   * texturing failed) or "dataset:<name>". Returns false if the marker could not be written.
   */
  public static boolean keepUnsavedScan(File datasetDir, String what) {
    if (what.isEmpty() && isUnsavedScan(datasetDir)) {
      //already marked (a rename that failed before): only move it out of the way
      String time = new java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.US).format(new java.util.Date());
      return datasetDir.renameTo(new File(getDatasetRoot(), UNSAVED_PREFIX + time));
    }
    try (java.io.FileOutputStream out = new java.io.FileOutputStream(new File(datasetDir, UNSAVED_MARKER))) {
      out.write(what.getBytes());
    } catch (Exception e) {
      Log.e(TAG, "Unable to mark " + datasetDir + " as unsaved", e);
      return false;
    }
    String time = new java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.US).format(new java.util.Date());
    File kept = new File(getDatasetRoot(), UNSAVED_PREFIX + time);
    if (datasetDir.renameTo(kept))
      Log.w(TAG, "Unsaved scan kept as " + kept);
    else
      Log.w(TAG, "Unsaved scan kept in " + datasetDir + " (marked)");
    return true;
  }

  /** True if this dataset directory holds a scan that is still waiting to be saved. */
  public static boolean isUnsavedScan(File datasetDir) {
    return new File(datasetDir, UNSAVED_MARKER).exists();
  }

  /** Scans kept by keepUnsavedScan (including a marked live dataset). */
  public static List<File> listUnsavedScans() {
    List<File> output = new ArrayList<>();
    File[] files = getDatasetRoot().listFiles();
    if (files != null)
      for (File f : files)
        if (f.isDirectory() && isUnsavedScan(f) && (f.getName().startsWith(UNSAVED_PREFIX) || f.equals(getTempPath())))
          output.add(f);
    return output;
  }

  /**
   * Tries again to save a kept scan into Documents. Returns the saved model or dataset
   * folder, or null if it still fails (the scan stays kept).
   */
  public static File saveUnsavedScan(File dir) {
    String what;
    try {
      what = new String(java.nio.file.Files.readAllBytes(new File(dir, UNSAVED_MARKER).toPath())).trim();
    } catch (Exception e) {
      Log.e(TAG, "Unreadable marker in " + dir, e);
      return null;
    }
    String name = dir.getName().startsWith(UNSAVED_PREFIX) ? dir.getName().substring(UNSAVED_PREFIX.length()) :
            new java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.US).format(new java.util.Date());
    File marker = new File(dir, UNSAVED_MARKER);
    if (what.startsWith("model:") || what.startsWith("modeldataset:")) {
      boolean keepDataset = what.startsWith("modeldataset:");
      File saved = Exporter.export(new File(dir, what.substring(what.indexOf(':') + 1)), name);
      if (saved == null)
        return null;
      marker.delete();
      if (!keepDataset)
        deleteRecursive(dir);
      else if (saveDataset(dir, name) == null)
        keepUnsavedScan(dir, "dataset:" + name);
      return saved;
    }
    if (what.startsWith("dataset:")) {
      marker.delete();
      File saved = saveDataset(dir, what.substring(8));
      if (saved == null)
        keepUnsavedScan(dir, what);
      return saved;
    }
    return null;
  }

  /**
   * Moves a scan dataset (directory) to Documents/3D Live Scanner/<name>.dataset, without
   * the mesh previews (.bin, only needed while scanning). Null if the move failed (the
   * directory is then left complete).
   */
  public static File saveDataset(File dir, String name) {
    File[] files = dir.listFiles();
    if (files != null)
      for (File file : files)
        if (file.getName().endsWith(".bin") && file.delete())
          Log.d(TAG, file + " deleted");
    File dataset = new File(getPath(false), name + Exporter.EXT_DATASET);
    if (IO.move(dir, dataset)) {
      Log.d(TAG, "Dataset saved as " + dataset);
      return dataset;
    }
    Log.e(TAG, "Saving the dataset to " + dataset + " failed");
    return null;
  }

  public static boolean hasFilesToMigrate(Context context) {
    String key = "MIGRATION_DONE";
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    if (pref.getBoolean(key, false)) {
      return false;
    }
    SharedPreferences.Editor e = pref.edit();
    e.putBoolean(key, true);
    e.commit();

    String olddir = Environment.getExternalStorageDirectory().getPath() + OLD_MODEL_DIRECTORY;
    String newdir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOCUMENTS).getPath() + OLD_MODEL_DIRECTORY;
    if (new File(olddir).exists()) {
      File[] files = new File(olddir).listFiles();
      if ((files != null) && (files.length > 0)) {
        return true;
      }
    }
    if (new File(newdir).exists()) {
      File[] files = new File(newdir).listFiles();
      if ((files != null) && (files.length > 0)) {
        return true;
      }
    }
    return false;
  }

  private static void migrate(String olddir, String newdir) {
    Log.d(TAG, "Migrating " + olddir + " into " + newdir);
    if (new File(olddir).exists()) {
      boolean ok = true;
      File[] files = new File(olddir).listFiles();
      if (files != null) {
        for (File file : files) {
          if (file.renameTo(new File(newdir, file.getName()))) {
            Log.d(TAG, file.getName() + " migrated");
          } else {
            Log.d(TAG, "Unable to migrate " + file.getName());
            ok = false;
          }
        }
      }
      if (ok) {
        if (new File(olddir).delete()) {
          Log.d(TAG, "Directory " + olddir + " deleted");
        }
      }
    }
  }
}
