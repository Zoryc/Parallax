package com.lvonasek.arcore3dscanner.ml;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.util.Log;
import android.widget.ProgressBar;

import com.lvonasek.arcore3dscanner.R;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Downloads the AI-depth model from the GitHub Release (ModelInfo.RELEASE_URL) into app-specific
 * storage, with progress and cancel, and accepts it only if its SHA-256 matches ModelInfo. A plain
 * HTTPS file download: no Play Store mechanism, nothing is executed.
 */
public final class ModelDownloader {

  private static final String TAG = "3DScanAI";

  public interface Callback {
    void onDone(boolean ok);
  }

  private ModelDownloader() {}

  public static boolean isOnline(Context context) {
    ConnectivityManager cm = (ConnectivityManager) context.getSystemService(Context.CONNECTIVITY_SERVICE);
    if (cm == null)
      return false;
    try {
      Network network = cm.getActiveNetwork();
      NetworkCapabilities caps = network == null ? null : cm.getNetworkCapabilities(network);
      return caps != null && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET);
    } catch (SecurityException e) {
      return true;   // cannot tell: try the download, its error explains the rest
    }
  }

  /** Asks whether to download; explains how to get the model when there is no network. */
  public static void offer(Activity activity, Callback callback) {
    ModelInfo model = ModelInfo.DEFAULT;
    if (!isOnline(activity)) {
      showManual(activity, activity.getString(R.string.ai_depth_offline));
      callback.onDone(false);
      return;
    }
    String size = model.bytes > 0 ? String.format(Locale.US, "%.0f MB", model.bytes / 1e6) : "~100 MB";
    new AlertDialog.Builder(activity)
            .setTitle(R.string.ai_depth)
            .setMessage(activity.getString(R.string.ai_depth_download_question, size, model.licence))
            .setPositiveButton(R.string.ai_depth_download, (d, w) -> download(activity, callback))
            .setNegativeButton(android.R.string.cancel, (d, w) -> callback.onDone(false))
            .setOnCancelListener(d -> callback.onDone(false))
            .show();
  }

  /** How to install the model without the in-app download (adb push into app-specific storage). */
  public static void showManual(Activity activity, String reason) {
    ModelInfo model = ModelInfo.DEFAULT;
    File manual = AiDepth.getManualFile(activity, model);
    String path = manual == null ? "Android/data/" + activity.getPackageName() + "/files/ml/" + model.file
            : manual.getAbsolutePath();
    new AlertDialog.Builder(activity)
            .setTitle(R.string.ai_depth)
            .setMessage(reason + "\n\n" + activity.getString(R.string.ai_depth_manual, model.getUrl(), path))
            .setPositiveButton(android.R.string.ok, null)
            .show();
  }

  static void download(Activity activity, Callback callback) {
    ModelInfo model = ModelInfo.DEFAULT;
    AtomicBoolean cancelled = new AtomicBoolean(false);
    ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
    bar.setMax(1000);
    bar.setPadding(48, 24, 48, 24);
    AlertDialog dialog = new AlertDialog.Builder(activity)
            .setTitle(R.string.ai_depth_downloading)
            .setView(bar)
            .setCancelable(false)
            .setNegativeButton(android.R.string.cancel, (d, w) -> cancelled.set(true))
            .show();
    new Thread(() -> {
      String error = fetch(activity, model, cancelled, (done, total) -> activity.runOnUiThread(() -> {
        bar.setIndeterminate(total <= 0);
        if (total > 0)
          bar.setProgress((int) (1000 * done / total));
      }));
      activity.runOnUiThread(() -> {
        if (dialog.isShowing())
          dialog.dismiss();
        if (error == null) {
          callback.onDone(true);
        } else {
          if (!cancelled.get())
            showManual(activity, activity.getString(R.string.ai_depth_download_failed, error));
          callback.onDone(false);
        }
      });
    }, "ai-model-download").start();
  }

  interface Progress {
    void update(long done, long total);
  }

  /** Downloads to a .part file, checks size and SHA-256, renames. Returns null or an error text. */
  static String fetch(Context context, ModelInfo model, AtomicBoolean cancelled, Progress progress) {
    File target = AiDepth.getDownloadedFile(context, model);
    File part = new File(target.getPath() + ".part");
    File dir = target.getParentFile();
    if (dir != null && !dir.isDirectory() && !dir.mkdirs())
      return "cannot create " + dir;
    HttpURLConnection connection = null;
    try {
      URL url = new URL(model.getUrl());
      connection = (HttpURLConnection) url.openConnection();
      connection.setInstanceFollowRedirects(true);   // GitHub redirects release assets (https -> https)
      connection.setConnectTimeout(15000);
      connection.setReadTimeout(30000);
      int code = connection.getResponseCode();
      if (code != HttpURLConnection.HTTP_OK)
        return "HTTP " + code;
      long total = connection.getContentLengthLong();
      MessageDigest digest = MessageDigest.getInstance("SHA-256");
      long done = 0;
      try (InputStream in = connection.getInputStream(); OutputStream out = new FileOutputStream(part)) {
        byte[] buffer = new byte[1 << 16];
        int n;
        long last = 0;
        while ((n = in.read(buffer)) > 0) {
          if (cancelled.get())
            throw new InterruptedException("cancelled");
          out.write(buffer, 0, n);
          digest.update(buffer, 0, n);
          done += n;
          if (done - last > (1 << 20)) {
            progress.update(done, total);
            last = done;
          }
        }
      }
      String sha = AiDepth.toHex(digest.digest());
      if ((model.bytes > 0) && (done != model.bytes)) {
        part.delete();
        return "size " + done + " instead of " + model.bytes;
      }
      if (!sha.equalsIgnoreCase(model.sha256)) {
        part.delete();
        Log.e(TAG, "model download: SHA-256 " + sha + " does not match " + model.sha256);
        return "SHA-256 mismatch";
      }
      if (target.exists() && !target.delete())
        return "cannot replace " + target;
      if (!part.renameTo(target))
        return "cannot rename " + part;
      Log.i(TAG, "model downloaded: " + target + " (" + done + " bytes, sha256 " + sha + ")");
      return null;
    } catch (InterruptedException e) {
      part.delete();
      return "cancelled";
    } catch (Exception e) {
      Log.e(TAG, "model download failed", e);
      part.delete();
      return e.getClass().getSimpleName() + (e.getMessage() != null ? ": " + e.getMessage() : "");
    } finally {
      if (connection != null)
        connection.disconnect();
    }
  }

  /** Deletes the downloaded model (not one placed by hand). Returns true if it is gone. */
  public static boolean delete(Context context) {
    File target = AiDepth.getDownloadedFile(context, ModelInfo.DEFAULT);
    new File(target.getPath() + ".part").delete();
    return !target.exists() || target.delete();
  }
}
