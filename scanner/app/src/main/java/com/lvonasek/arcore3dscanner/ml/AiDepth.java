package com.lvonasek.arcore3dscanner.ml;

import android.content.Context;
import android.content.SharedPreferences;
import android.preference.PreferenceManager;
import android.util.Log;
import android.widget.Toast;

import com.lvonasek.arcore3dscanner.R;
import com.lvonasek.arcore3dscanner.main.JNI;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.security.MessageDigest;

/**
 * Optional "Enhance with AI depth" (step 5), off by default. After a scan is saved, the
 * post-processing rebuilds the model from the scan's dataset with on-device AI depth filling the
 * gaps of ARCore's depth (common/ml/ai_rebuild.cc), then textures it as usual. With the setting off
 * or without a model nothing of this runs: no ML library is loaded and live scanning is unchanged.
 *
 * Model files (ModelInfo.DEFAULT.file):
 *  - downloaded by the app (ModelDownloader): getFilesDir()/ml/, checked against the SHA-256;
 *  - placed by hand for testing: getExternalFilesDir(null)/ml/, i.e.
 *    adb push model.tflite /sdcard/Android/data/com.lvonasek.arcore3dscanner/files/ml/
 */
public final class AiDepth {

  private static final String TAG = "3DScanAI";
  // guarded by AiDepth.class: a cancel is only sent to a rebuild that is running, and one that
  // came (sCancelled) is honoured until enhance() has decided which model is used
  private static boolean sRunning = false;
  private static boolean sCancelled = false;

  private AiDepth() {}

  public static boolean isEnabled(Context context) {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    return pref.getBoolean(context.getString(R.string.pref_ai_depth), false);
  }

  public static void setEnabled(Context context, boolean on) {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    pref.edit().putBoolean(context.getString(R.string.pref_ai_depth), on).apply();
  }

  /** Where the app keeps the downloaded model. */
  public static File getDownloadedFile(Context context, ModelInfo model) {
    return new File(new File(context.getFilesDir(), "ml"), model.file);
  }

  /** Where a model placed with adb push is looked for (app-specific external storage). */
  public static File getManualFile(Context context, ModelInfo model) {
    File dir = context.getExternalFilesDir(null);
    return dir == null ? null : new File(new File(dir, "ml"), model.file);
  }

  /** The model file to use, or null: the downloaded one, else one placed by hand. */
  public static File findModel(Context context, ModelInfo model) {
    File downloaded = getDownloadedFile(context, model);
    if (downloaded.isFile() && downloaded.length() > 0)
      return downloaded;
    File manual = getManualFile(context, model);
    if ((manual != null) && manual.isFile() && manual.length() > 0)
      return manual;
    return null;
  }

  public static boolean isModelAvailable(Context context) {
    return findModel(context, ModelInfo.DEFAULT) != null;
  }

  /** Lower-case hex SHA-256 of a file, or "" on error. */
  public static String sha256(File file) {
    try (InputStream in = new FileInputStream(file)) {
      MessageDigest digest = MessageDigest.getInstance("SHA-256");
      byte[] buffer = new byte[1 << 16];
      int n;
      while ((n = in.read(buffer)) > 0)
        digest.update(buffer, 0, n);
      return toHex(digest.digest());
    } catch (Exception e) {
      Log.e(TAG, "sha256 " + file, e);
      return "";
    }
  }

  static String toHex(byte[] bytes) {
    StringBuilder sb = new StringBuilder();
    for (byte b : bytes)
      sb.append(String.format("%02x", b & 0xff));
    return sb.toString();
  }

  /**
   * Called by the post-processing (Main, before texturing) with the ARCore-only model it would
   * texture. If AI depth is on and a model is present, rebuilds the model from the dataset with
   * AI depth, saves it next to the input as model_ai.obj and returns that file (the caller deletes
   * it after texturing); otherwise, on failure or after cancelIfRunning(), returns null and the
   * caller keeps the ARCore-only model.
   */
  public static File enhance(Context context, File input) {
    if (!isEnabled(context))
      return null;
    ModelInfo model = ModelInfo.DEFAULT;
    File file = findModel(context, model);
    if (file == null) {
      Log.i(TAG, "AI depth is on but no model file: " + getDownloadedFile(context, model) + " / " + getManualFile(context, model));
      return null;
    }
    if (!file.equals(getDownloadedFile(context, model)))
      Log.i(TAG, "using the model placed by hand: " + file + " (sha256 " + sha256(file) + ")");
    File output = new File(input.getParentFile(), "model_ai.obj");
    File temp = new File(input.getParentFile(), "model_ai.tmp.obj");
    synchronized (AiDepth.class) {
      sRunning = true;
      sCancelled = false;
    }
    try {
      boolean ok = nativeRebuild(file.getAbsolutePath(), model.name, model.version, model.kind, model.width,
              model.height, model.promptWidth, model.promptHeight, model.fp16);
      Log.i(TAG, "AI depth: " + nativeLastResult());
      if (!ok)
        return null;
      // a half-written model never takes the place of model_ai.obj
      if (!JNI.save(temp.getAbsolutePath().getBytes()) || !temp.renameTo(output)) {
        Log.e(TAG, "AI depth: saving " + output + " failed");
        removeIntermediate(temp);
        removeIntermediate(output);
        return null;
      }
      // a Back/Cancel during the save (after the rebuild ended) still skips the AI model: the
      // user saw "AI depth skipped". From here on a Back is not a skip any more.
      boolean cancelled;
      synchronized (AiDepth.class) {
        cancelled = sCancelled;
        sRunning = false;
      }
      if (cancelled) {
        Log.i(TAG, "AI depth: skipped by the user while saving, the ARCore-only model is used");
        removeIntermediate(output);
        return null;
      }
      return output;
    } finally {
      synchronized (AiDepth.class) {
        sRunning = false;
        nativeResetCancel();   // a cancel that came too late must not stop the next rebuild
      }
    }
  }

  /**
   * Deletes the model_ai.obj that enhance() returned, the .mtl texturing wrote next to it, the
   * model_ai.tmp.mtl that JNI.save wrote with the temporary file (the .obj was renamed, not it)
   * and the files Poisson reconstruction writes next to its input (removePoissonIntermediate).
   */
  public static void removeIntermediate(File ai) {
    if (ai == null)
      return;
    String path = ai.getPath();
    String base = path.substring(0, path.length() - 4);           // without ".obj"
    String tmpBase = base.endsWith(".tmp") ? base : base + ".tmp";
    for (File f : new File[] {ai, new File(base + ".mtl"), new File(tmpBase + ".obj"), new File(tmpBase + ".mtl")}) {
      if (f.exists() && !f.delete())
        Log.w(TAG, "could not delete " + f);
    }
    removePoissonIntermediate(ai);
  }

  /** Poisson reconstruction (postproc/poisson.cc) leaves <model>-before_poisson.ply and
   *  <model>-after_poisson.ply next to the model it rebuilt: deletes them. */
  public static void removePoissonIntermediate(File model) {
    if (model == null)
      return;
    for (String suffix : new String[] {"-before_poisson.ply", "-after_poisson.ply"}) {
      File f = new File(model.getPath() + suffix);
      if (f.exists() && !f.delete())
        Log.w(TAG, "could not delete " + f);
    }
  }

  /**
   * Back or Cancel pressed while the post-processing runs (FileManager): stops the AI depth
   * rebuild, and the post-processing textures the ARCore-only model instead. Returns true if a
   * rebuild was running (the caller then does nothing else). Call on the UI thread.
   */
  public static boolean cancelIfRunning(Context context) {
    synchronized (AiDepth.class) {
      if (!sRunning)
        return false;
      sCancelled = true;
      nativeCancel();
    }
    Log.i(TAG, "AI depth: skipped by the user");
    Toast.makeText(context, R.string.ai_depth_skipped, Toast.LENGTH_LONG).show();
    return true;
  }

  private static native boolean nativeRebuild(String modelPath, String name, String version, int kind,
                                              int width, int height, int promptWidth, int promptHeight,
                                              boolean fp16);

  private static native void nativeCancel();

  private static native void nativeResetCancel();

  private static native String nativeLastResult();
}
