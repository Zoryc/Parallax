package com.lvonasek.arcore3dscanner.ui;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.preference.PreferenceManager;
import android.util.Log;

import com.lvonasek.arcore3dscanner.R;
import com.lvonasek.arcore3dscanner.main.JNI;

/**
 * Runs saving and post-processing (Tango3DR texturing, Poisson) of a scan.
 *
 * It is a foreground service of type dataSync ("local file processing"), so the system
 * does not stop it when the user leaves the app during the minutes the work can take
 * (review A4; targetSdk 34+ requires the type). The work itself runs on a background
 * thread; the notification shows the same progress text as the file manager.
 *
 * Process lifetime (unchanged on purpose): the native side keeps all scan state in one
 * static object (static oc::App in app.cc), so every flow ends by restarting the
 * process. finish() and forceState() store the next step in the preferences
 * (SERVICE_RUNNING negative, SERVICE_LINK) and call System.exit(0); Android then
 * recreates the task and FileManager.onResume continues from the stored state. Replacing
 * this needs an explicit native Reset() first; see docs/TESTING.md.
 */
public class Service extends android.app.Service
{
  public static final String SERVICE_LINK = "service_link";
  public static final String SERVICE_RUNNING = "service_running";
  /** Last native error of a finished job (JNI.takeError()), shown by FileManager. */
  public static final String SERVICE_ERROR = "service_error";
  /** Texturing failed: the link is the untextured model; keep the dataset as well. */
  public static final String SERVICE_KEEP_DATASET = "service_keep_dataset";
  public static final String SERVICE_SAVING_AS = "service_saving_as";

  public static final int SERVICE_NOT_RUNNING = 0;
  public static final int SERVICE_POSTPROCESS = 1;
  public static final int SERVICE_SAVE = 2;
  public static final int SERVICE_SKETCHFAB = 3;
  public static final int SERVICE_PHOTOGRAMMETRY = 4;

  private static final String CHANNEL_ID = "processing";
  private static final int NOTIFICATION_ID = 1;
  private static final String TAG = "arcore_app";

  private static Runnable action;
  private static String message;
  private static String messageNotification;
  private static AbstractActivity parent;
  private static boolean running;
  private static Service service;

  @Override
  public synchronized void onCreate() {
    super.onCreate();
    AbstractActivity.setAppContext(this);
    AbstractActivity.getDebugFailures();
    service = this;
    message = "";

    // Started with startForegroundService: go to the foreground at once, whatever
    // happens next (the system kills the app if this is not done within seconds).
    startInForeground(messageNotification);

    if ((parent == null) || (action == null)) {
      // Restarted by the system after the process died: the job (a Runnable in the
      // old process) is gone, so there is nothing to continue.
      Log.w(TAG, "Service started without a job, stopping");
      stopSelf();
      return;
    }
    if ((getRunning(parent) == SERVICE_POSTPROCESS) || (getRunning(parent) == SERVICE_SAVE)) {
      running = true;
      new Thread(() -> {
        while(running) {
          setMessage(JNI.getEvent(Service.this.getResources()));
          updateNotification();
          try
          {
            Thread.sleep(1000);
          } catch (Exception e)
          {
            e.printStackTrace();
          }
        }
        message = "";
      }, "service-progress").start();
    }
    Runnable job = action;
    new Thread(job::run, "service-job").start();
  }

  @Override
  public int onStartCommand(Intent intent, int flags, int startId)
  {
    // The job cannot survive the death of its process (see onCreate), so do not ask
    // the system to restart the service.
    return START_NOT_STICKY;
  }

  @Override
  public IBinder onBind(Intent intent)
  {
    return null;
  }

  private void startInForeground(String text) {
    Notification notification = buildNotification(text);
    try {
      if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
        startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC);
      } else {
        startForeground(NOTIFICATION_ID, notification);
      }
    } catch (Exception e) {
      // e.g. ForegroundServiceStartNotAllowedException: the job still runs as a
      // normal service, as it did before.
      Log.e(TAG, "startForeground failed", e);
    }
  }

  private Notification buildNotification(String text) {
    NotificationManager manager = getSystemService(NotificationManager.class);
    if (manager.getNotificationChannel(CHANNEL_ID) == null) {
      NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
              getString(R.string.notification_channel), NotificationManager.IMPORTANCE_LOW);
      manager.createNotificationChannel(channel);
    }
    Intent open = new Intent(this, Initializator.class);
    open.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
    PendingIntent pending = PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE);
    String title = text == null ? getString(R.string.app_name) : text;
    return new Notification.Builder(this, CHANNEL_ID)
            .setSmallIcon(R.drawable.ic_save_small)
            .setContentTitle(title)
            .setContentText(message == null ? "" : message)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(pending)
            .build();
  }

  private void updateNotification() {
    try {
      NotificationManager manager = getSystemService(NotificationManager.class);
      manager.notify(NOTIFICATION_ID, buildNotification(messageNotification));
    } catch (Exception e) {
      e.printStackTrace();
    }
  }

  /** Remembers a native error of the finished job so FileManager can show it. */
  private static void storeError(SharedPreferences.Editor e) {
    String error = "";
    try {
      error = JNI.takeError();
    } catch (Throwable t) {
      // native library not loaded in this process: no native error to report
    }
    e.putString(SERVICE_ERROR, error);
    if (!error.isEmpty())
      Log.e(TAG, "Job finished with native error: " + error);
  }

  /** Like finish(link), and FileManager also keeps the scan's dataset (texturing failed). */
  public static synchronized void finishKeepingDataset(String link)
  {
    Context context = service != null ? service : parent;
    PreferenceManager.getDefaultSharedPreferences(context).edit().putBoolean(SERVICE_KEEP_DATASET, true).commit();
    finish(link);
  }

  /** Whether the last job asked to keep the dataset. It stays set until reset(), so a save
   *  that is interrupted and run again still keeps it. */
  public static synchronized boolean isKeepDataset(Context context)
  {
    return PreferenceManager.getDefaultSharedPreferences(context).getBoolean(SERVICE_KEEP_DATASET, false);
  }

  /** The name (without extension) the finished scan is being saved as, "" if none: a save
   *  that was interrupted goes on under the same name. Cleared by reset(). */
  public static synchronized String getSavingAs(Context context)
  {
    return PreferenceManager.getDefaultSharedPreferences(context).getString(SERVICE_SAVING_AS, "");
  }

  public static synchronized void setSavingAs(Context context, String name)
  {
    PreferenceManager.getDefaultSharedPreferences(context).edit().putString(SERVICE_SAVING_AS, name).commit();
  }

  public static synchronized void finish(String link)
  {
    running = false;
    Context context = service != null ? service : parent;
    SharedPreferences.Editor e = PreferenceManager.getDefaultSharedPreferences(context).edit();
    e.putInt(SERVICE_RUNNING, -Math.abs(getRunning(context)));
    e.putString(SERVICE_LINK, link);
    storeError(e);
    e.commit();
    if (service != null)
      service.stopSelf();
    // Deliberate process restart, see the class comment.
    System.exit(0);
  }

  public static synchronized void forceState(AbstractActivity activity, String link, int state)
  {
    running = false;
    SharedPreferences.Editor e = PreferenceManager.getDefaultSharedPreferences(activity).edit();
    e.putInt(SERVICE_RUNNING, -Math.abs(state));
    e.putString(SERVICE_LINK, link);
    storeError(e);
    e.commit();
    // Deliberate process restart, see the class comment.
    System.exit(0);
  }

  public static synchronized void interrupt() {
    messageNotification = null;
    message = null;
  }

  public static synchronized void process(String message, int serviceId, AbstractActivity activity, Runnable runnable)
  {
    action = runnable;
    parent = activity;
    messageNotification = message;

    SharedPreferences.Editor e = PreferenceManager.getDefaultSharedPreferences(activity).edit();
    e.putInt(SERVICE_RUNNING, serviceId);
    e.putString(SERVICE_LINK, "");
    e.putString(SERVICE_ERROR, "");
    e.putBoolean(SERVICE_KEEP_DATASET, false); //a new job: nothing of an earlier save applies
    e.putString(SERVICE_SAVING_AS, "");
    e.commit();
    activity.runOnUiThread(() -> {
      try {
        activity.startForegroundService(new Intent(activity, Service.class));
      } catch (IllegalStateException notAllowed) {
        // ForegroundServiceStartNotAllowedException (Android 12+, a subclass) when the
        // app is already in the background, e.g. Home pressed during the save flow. Run
        // the job anyway, without the service (as before step 3); finish() and reset()
        // work without a service instance.
        Log.e(TAG, "Foreground service not allowed, running the job without it", notAllowed);
        setMessage(""); // getMessage() == null would make FileManager say "failed"
        Runnable job = action;
        new Thread(job::run, "service-job").start();
      }
    });
  }

  public static synchronized String getLink(Context context)
  {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    return pref.getString(SERVICE_LINK, "");
  }

  /** The native error the last job finished with, or "" (and clears it). */
  public static synchronized String takeError(Context context)
  {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    String error = pref.getString(SERVICE_ERROR, "");
    if (!error.isEmpty())
      pref.edit().putString(SERVICE_ERROR, "").apply();
    return error;
  }

  public static synchronized String getMessage()
  {
    if (messageNotification == null)
      return null;
    if (message == null)
      return null;
    return messageNotification + "\n" + message;
  }

  public static synchronized int getRunning(Context context)
  {
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(context);
    return pref.getInt(SERVICE_RUNNING, SERVICE_NOT_RUNNING);
  }

  private static synchronized void setMessage(String msg)
  {
    message = msg;
  }

  public static synchronized void setMessageNotification(String msg)
  {
    messageNotification = msg;
  }

  public static synchronized void reset(Context context)
  {
    // Was service.stopService(new Intent(parent, ...)): a NullPointerException when
    // called in a new process (parent == null), seen on the phone after every scan.
    try
    {
      context.stopService(new Intent(context, Service.class));
    } catch(Exception e)
    {
      e.printStackTrace();
    }
    SharedPreferences.Editor e = PreferenceManager.getDefaultSharedPreferences(context).edit();
    e.putInt(SERVICE_RUNNING, SERVICE_NOT_RUNNING);
    e.putString(SERVICE_LINK, "");
    //the finished job is done with: in the same commit, so a kill cannot leave half of it
    e.putBoolean(SERVICE_KEEP_DATASET, false);
    e.putString(SERVICE_SAVING_AS, "");
    e.commit();
  }
}
