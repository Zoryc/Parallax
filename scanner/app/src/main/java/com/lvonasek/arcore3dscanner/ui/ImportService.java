package com.lvonasek.arcore3dscanner.ui;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.widget.Toast;

import com.lvonasek.arcore3dscanner.R;

import java.io.File;

/**
 * Runs Settings > "Import scans from another folder…" (ScanImport) as a foreground service of
 * type dataSync, so a long copy goes on when the user leaves Settings or the app. The
 * notification shows the progress and has a Cancel button; a cancelled or failed model leaves
 * nothing behind (ScanImport copies into a temporary folder). Started only by
 * ScanImporter.onActivityResult, which sets ScanImporter.RUNNING; this service clears it.
 *
 * Unlike ui.Service it does not touch the native scan state and does not restart the process.
 */
public class ImportService extends android.app.Service {

  private static final String TAG = "ScanImporter";
  private static final String ACTION_CANCEL = "com.lvonasek.arcore3dscanner.IMPORT_CANCEL";
  private static final String CHANNEL_ID = "import";
  private static final int NOTIFICATION_ID = 2;

  private volatile boolean mCancelled = false;
  private boolean mStarted = false;
  private long mLastUpdate = 0;
  private Handler mMain;

  @Override
  public void onCreate() {
    super.onCreate();
    mMain = new Handler(Looper.getMainLooper());
  }

  @Override
  public int onStartCommand(Intent intent, int flags, int startId) {
    if ((intent != null) && ACTION_CANCEL.equals(intent.getAction())) {
      mCancelled = true;
      if (!mStarted)
        stopSelf();
      return START_NOT_STICKY;
    }
    // Started with startForegroundService: go to the foreground at once.
    startInForeground(getString(R.string.import_scans_running), null);
    Uri tree = intent == null ? null : intent.getData();
    if (mStarted || (tree == null)) {
      // a second start while one runs, or a restart without a job: nothing to do
      if (!mStarted) {
        ScanImporter.RUNNING.set(false);
        stopSelf();
      }
      return START_NOT_STICKY;
    }
    mStarted = true;
    new Thread(() -> run(tree), "scan-import").start();
    return START_NOT_STICKY;
  }

  private void run(Uri tree) {
    File target = new File(AbstractActivity.getScansPath());
    ScanImport.sweep(target); //leftovers of an import that was killed half-way
    ScanImport importer = new ScanImport(ScanImporter.source(getContentResolver(), tree), target,
            new ScanImport.Listener() {
              @Override
              public void progress(ScanImport state, String name) {
                long now = SystemClock.uptimeMillis();
                if ((name == null) && (now - mLastUpdate < 500))
                  return;
                mLastUpdate = now;
                startInForeground(getString(R.string.import_scans_running),
                        getString(R.string.import_scans_progress, state.imported, name == null ? "" : name));
              }

              @Override
              public boolean isCancelled() {
                return mCancelled;
              }
            });
    try {
      importer.run(null);
    } catch (Exception e) {
      Log.e(TAG, "Import failed", e);
      importer.failed++;
    } finally {
      ScanImporter.releasePermission(getContentResolver(), tree);
    }
    Log.i(TAG, "Import of " + tree + ": imported " + importer.imported + ", skipped " + importer.skipped
            + ", ignored " + importer.ignored + ", failed " + importer.failed + (importer.cancelled ? ", cancelled" : ""));
    final String msg = importer.cancelled
            ? getString(R.string.import_scans_cancelled, importer.imported)
            : getString(R.string.import_scans_result, importer.imported, importer.skipped, importer.ignored, importer.failed);
    mMain.post(() -> {
      ScanImporter.RUNNING.set(false);
      Toast.makeText(getApplicationContext(), msg, Toast.LENGTH_LONG).show();
      ScanImporter.notifyFinished();
      stopForeground(STOP_FOREGROUND_REMOVE);
      stopSelf();
    });
  }

  /** Android 15+: a dataSync service may run 6 hours a day; stop cleanly when that is used up. */
  @Override
  public void onTimeout(int startId, int fgsType) {
    Log.w(TAG, "Foreground service time limit reached, cancelling the import");
    mCancelled = true;
  }

  @Override
  public IBinder onBind(Intent intent) {
    return null;
  }

  private void startInForeground(String title, String text) {
    NotificationManager manager = getSystemService(NotificationManager.class);
    if (manager.getNotificationChannel(CHANNEL_ID) == null)
      manager.createNotificationChannel(new NotificationChannel(CHANNEL_ID,
              getString(R.string.import_scans), NotificationManager.IMPORTANCE_LOW));
    Intent cancel = new Intent(this, ImportService.class).setAction(ACTION_CANCEL);
    PendingIntent cancelPending = PendingIntent.getService(this, 0, cancel, PendingIntent.FLAG_IMMUTABLE);
    Notification.Builder builder = new Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_stat_parallax)
            .setContentTitle(title)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setProgress(0, 0, true)
            .addAction(new Notification.Action.Builder(null, getString(android.R.string.cancel), cancelPending).build());
    if (text != null)
      builder.setContentText(text);
    try {
      if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
        startForeground(NOTIFICATION_ID, builder.build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
      else
        startForeground(NOTIFICATION_ID, builder.build());
    } catch (Exception e) {
      // e.g. ForegroundServiceStartNotAllowedException: the copy still runs as a normal service
      Log.e(TAG, "startForeground failed", e);
    }
  }
}
