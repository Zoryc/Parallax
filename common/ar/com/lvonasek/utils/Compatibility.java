package com.lvonasek.utils;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraManager;
import android.os.Build;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;

import com.google.ar.core.ArCoreApk;
import com.google.ar.core.CameraConfig;
import com.google.ar.core.Config;
import com.google.ar.core.Session;
import com.huawei.hiar.ARConfigBase;
import com.huawei.hiar.ARSession;
import com.huawei.hiar.ARWorldTrackingConfig;

public class Compatibility {

    private static final String TAG = "Compatibility";
    private static final String AR_ENGINE_SERVICE = "com.huawei.arengine.service";

    /** Set once checkAvailability has given a definite (non-transient) "supported" answer. */
    private static volatile boolean sArCoreDeviceSupported = false;

    /** Last non-transient answer of checkAvailability, or null before the first one. */
    private static volatile ArCoreApk.Availability sArCoreAvailability = null;

    private static boolean isMainThread() {
        return Looper.myLooper() == Looper.getMainLooper();
    }

    /**
     * ArCoreApk.checkAvailability. On a background thread it waits up to ~2 s while
     * ARCore is still checking (UNKNOWN_CHECKING is transient: the first call on a cold
     * start often returns it). On the UI thread it never waits: it asks once and, if the
     * answer is transient, returns the last definite answer if there is one. Call
     * {@link #checkArCoreAvailabilityAsync} first so the UI thread gets a definite answer.
     */
    public static ArCoreApk.Availability getArCoreAvailability(Context context) {
        ArCoreApk.Availability availability = ArCoreApk.Availability.UNKNOWN_ERROR;
        boolean mainThread = isMainThread();
        try {
            long deadline = SystemClock.uptimeMillis() + 2000;
            availability = ArCoreApk.getInstance().checkAvailability(context);
            while (!mainThread && availability.isTransient() && SystemClock.uptimeMillis() < deadline) {
                SystemClock.sleep(100);
                availability = ArCoreApk.getInstance().checkAvailability(context);
            }
        } catch (Exception e) {
            Log.e(TAG, "ArCoreApk.checkAvailability failed", e);
        }
        if (availability.isTransient() && (sArCoreAvailability != null)) {
            availability = sArCoreAvailability;
        } else if (!availability.isTransient()) {
            sArCoreAvailability = availability;
        }
        if (availability.isSupported()) {
            sArCoreDeviceSupported = true;
        }
        Log.i(TAG, "ARCore availability: " + availability + (mainThread ? " (UI thread)" : ""));
        return availability;
    }

    /** Set after the first background check, even if ARCore never gave a definite answer. */
    private static volatile boolean sCheckedInBackground = false;

    /**
     * True once a definite ARCore availability is known (so UI-thread calls are exact),
     * or once a background check has run (if ARCore still says "checking" after ~2 s,
     * callers go on with that answer instead of checking again forever).
     */
    public static boolean isArCoreAvailabilityKnown() {
        return (sArCoreAvailability != null) || sCheckedInBackground;
    }

    private static final Object sCheckLock = new Object();
    private static boolean sChecking = false;
    private static Activity sPendingActivity = null;
    private static Runnable sPendingDone = null;

    /**
     * Runs the (up to ~2 s) availability check on a background thread, then runs
     * onDone on the UI thread of the activity (unless it is finishing by then). Only one
     * check runs at a time: a call while one is running replaces the pending callback,
     * so repeated onResume calls run onDone once, for the latest activity.
     */
    public static void checkArCoreAvailabilityAsync(Activity activity, Runnable onDone) {
        synchronized (sCheckLock) {
            sPendingActivity = activity;
            sPendingDone = onDone;
            if (sChecking)
                return;
            sChecking = true;
        }
        Context app = activity.getApplicationContext();
        new Thread(() -> {
            getArCoreAvailability(app);
            sCheckedInBackground = true;
            Activity target;
            Runnable done;
            synchronized (sCheckLock) {
                target = sPendingActivity;
                done = sPendingDone;
                sPendingActivity = null;
                sPendingDone = null;
                sChecking = false;
            }
            if ((target != null) && (done != null)) {
                target.runOnUiThread(() -> {
                    if (!target.isFinishing() && !target.isDestroyed())
                        done.run();
                });
            }
        }, "arcore-availability").start();
    }

    /**
     * True if this phone supports ARCore, whether or not "Google Play Services for AR"
     * is installed or up to date (SUPPORTED_INSTALLED, SUPPORTED_APK_TOO_OLD or
     * SUPPORTED_NOT_INSTALLED). This does not depend on the Play Store being present.
     */
    public static boolean isArCoreSupported(Context context) {
        return sArCoreDeviceSupported || getArCoreAvailability(context).isSupported();
    }

    /** True if ARCore is supported and installed in a usable version. */
    public static boolean isArCoreInstalled(Context context) {
        return getArCoreAvailability(context) == ArCoreApk.Availability.SUPPORTED_INSTALLED;
    }

    public static boolean isHuaweiDevice() {
        String m = (Build.MANUFACTURER + " " + Build.BRAND).toLowerCase();
        return m.contains("huawei") || m.contains("honor");
    }

    public static boolean isArEngineInstalled(Context context) {
        try {
            context.getPackageManager().getPackageInfo(AR_ENGINE_SERVICE, 0);
            return true;
        } catch (PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    public static boolean hasToFSensor(Activity activity) {
        try {
            CameraManager manager = (CameraManager) activity.getSystemService(Context.CAMERA_SERVICE);
            for (String cameraId : manager.getCameraIdList()) {
                CameraCharacteristics characteristics = manager.getCameraCharacteristics(cameraId);
                Integer facing = characteristics.get(CameraCharacteristics.LENS_FACING);
                if (facing != null) {
                    if (facing == CameraCharacteristics.LENS_FACING_BACK) {
                        int[] ch = characteristics.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES);
                        if (ch != null) {
                            for (int c : ch) {
                                if (c == CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES_DEPTH_OUTPUT) {
                                    return true;
                                }
                            }
                        }
                    }
                }
            }
        } catch (Exception e) {
            e.printStackTrace();
        }
        return false;
    }

    public static boolean isARSupported(Context context) {
        if (isArCoreSupported(context)) {
            return true;
        }
        if (!isHuaweiDevice() && !isArEngineInstalled(context)) {
            return false;
        }
        try {
            ARSession session = new ARSession(context);
            ARWorldTrackingConfig config = new ARWorldTrackingConfig(session);
            session.configure(config);
            return true;
        } catch (Exception e) {
            e.printStackTrace();
            return false;
        }
    }

    public static boolean isARCoreSupportedAndUpToDate(Activity activity) {
        // Make sure ARCore is installed and supported on this device.
        ArCoreApk.Availability availability = getArCoreAvailability(activity);
        switch (availability) {
            case SUPPORTED_INSTALLED:
                break;
            case SUPPORTED_APK_TOO_OLD:
            case SUPPORTED_NOT_INSTALLED:
                try {
                    // Request ARCore installation or update if needed.
                    ArCoreApk.InstallStatus installStatus =
                            ArCoreApk.getInstance().requestInstall(activity, /*userRequestedInstall=*/ true);
                    switch (installStatus) {
                        case INSTALL_REQUESTED:
                            return false;
                        case INSTALLED:
                            break;
                    }
                } catch (Exception e) {
                    return false;
                }
                break;
            case UNKNOWN_ERROR:
            case UNKNOWN_CHECKING:
            case UNKNOWN_TIMED_OUT:
            case UNSUPPORTED_DEVICE_NOT_CAPABLE:
                return false;
        }
        return true;
    }

    public static boolean isDaydreamSupported(Context context)
    {
        Intent mainIntent = new Intent(Intent.ACTION_MAIN, null);
        mainIntent.addCategory(Intent.CATEGORY_LAUNCHER);
        for (ResolveInfo info : context.getPackageManager().queryIntentActivities( mainIntent, 0))
            if (info.activityInfo.packageName.compareTo("com.google.android.vr.home") == 0)
                return true;
        return false;
    }

    public static boolean isGoogleDepthSupported(Activity activity) {
        if (!isArCoreInstalled(activity)) {
            return false;
        }
        Session session = null;
        try {
            session = new Session(activity);
            return session.isDepthModeSupported(Config.DepthMode.RAW_DEPTH_ONLY);
        } catch (Exception e) {
            e.printStackTrace();
        } finally {
            if (session != null) session.close();
        }
        return false;
    }

    public static boolean isGoogleToFSupported(Activity activity) {
        if (!isArCoreInstalled(activity)) {
            return false;
        }
        Session session = null;
        try {
            session = new Session(activity);
            for (CameraConfig config : session.getSupportedCameraConfigs()) {
                if (config.getDepthSensorUsage() == CameraConfig.DepthSensorUsage.REQUIRE_AND_USE) {
                    return true;
                }
            }
        } catch (Exception e) {
            e.printStackTrace();
        } finally {
            if (session != null) session.close();
        }
        return false;
    }

    public static boolean isHuaweiToFSupported(Activity activity) {
        if (!isHuaweiDevice() && !isArEngineInstalled(activity)) return false;
        //blacklist Huawei Mate 20, Huawei Mate 20 RS, Huawei Mate 20 X
        if (Build.DEVICE.startsWith("HWHMA")) return false;
        if (Build.DEVICE.startsWith("HWLYA")) return false;
        if (Build.DEVICE.startsWith("HWEVR")) return false;
        //blacklist Huawei P20 Pro
        if (Build.DEVICE.startsWith("HW-01K")) return false;
        if (Build.DEVICE.startsWith("HWCLT")) return false;
        //blacklist Huawei P30
        if (Build.DEVICE.startsWith("HWELE")) return false;

        //blacklist devices without ToF sensor
        if (!hasToFSensor(activity)) return false;

        try {
            ARSession session = new ARSession(activity);
            ARWorldTrackingConfig config = new ARWorldTrackingConfig(session);
            config.setEnableItem(ARConfigBase.ENABLE_DEPTH | ARConfigBase.ENABLE_MESH);
            session.configure(config);
            return session.isSupported(config);
        } catch (Exception e) {
            e.printStackTrace();
            return false;
        }
    }

    public static boolean isPlayStoreSupported(Context context)
    {
        Intent mainIntent = new Intent(Intent.ACTION_MAIN, null);
        mainIntent.addCategory(Intent.CATEGORY_LAUNCHER);
        for (ResolveInfo info : context.getPackageManager().queryIntentActivities( mainIntent, 0))
            if (info.activityInfo.packageName.compareTo("com.android.vending") == 0)
                return true;
        return false;
    }

    /**
     * Picks the AR back end. ARCore is used on every phone that supports it, whether
     * or not the Play Store is installed (the app is sideloaded from GitHub, so "no
     * Play Store" says nothing about ARCore). Huawei AR Engine is used only on phones
     * without ARCore support that are Huawei/Honor phones or have the AR Engine
     * service installed. If neither applies, ARCore is still returned and the caller
     * shows the "ARCore not available" message (see isARSupported).
     */
    public static boolean shouldUseHuawei(Activity activity) {
        if (isArCoreSupported(activity)) {
            return false;
        }
        return isHuaweiDevice() || isArEngineInstalled(activity);
    }
}
