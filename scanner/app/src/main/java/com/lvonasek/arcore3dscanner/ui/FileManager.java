package com.lvonasek.arcore3dscanner.ui;

import android.Manifest;
import android.app.AlertDialog;
import android.app.Dialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.drawable.Drawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.preference.PreferenceManager;
import android.text.Html;
import android.util.Log;
import android.view.LayoutInflater;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.GridView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.RelativeLayout;
import android.widget.TextView;
import android.widget.Toast;

import com.google.ar.core.ArCoreApk;
import com.lvonasek.arcore3dscanner.R;
import com.lvonasek.arcore3dscanner.ml.AiDepth;
import com.lvonasek.arcore3dscanner.main.Exporter;
import com.lvonasek.arcore3dscanner.main.Main;
import com.lvonasek.utils.Compatibility;
import com.lvonasek.utils.IO;

import java.io.File;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.Locale;

public class FileManager extends AbstractActivity implements View.OnClickListener {
  private FileAdapter mAdapter;
  private GridView mList;
  private Button mAdd;
  private Button mCancel;
  private CheckBox mCheckbox;
  private ProgressBar mProgress;
  private TextView mText;
  private RelativeLayout mHeader;
  private LinearLayout mOptions;
  private TextView mName;
  private View mPosition;
  private View mRename;
  private View mShare;
  private static boolean allowedToAskForPermissions = true;
  private static boolean sArCoreMessageShown = false;
  // finishScanning is moving the scan into Documents (Back must not exit then)
  private static volatile boolean sSaving = false;
  private boolean mArCoreInstallRequested = false;
  private static final int NOTIFICATION_PERMISSION_CODE = 1988;

  @Override
  protected void onCreate(Bundle savedInstanceState)
  {
    super.onCreate(savedInstanceState);
    setContentView(R.layout.activity_files);

    boolean showPro = Compatibility.isPlayStoreSupported(this) && !isProVersion(this);
    findViewById(R.id.settings).setOnClickListener(this);

    mName = findViewById(R.id.name);
    mRename = findViewById(R.id.rename);
    mPosition = findViewById(R.id.position);
    mShare = findViewById(R.id.share);
    mHeader = findViewById(R.id.header);
    mOptions = findViewById(R.id.options);
    mPosition.setOnClickListener(this);
    mRename.setOnClickListener(this);
    mShare.setOnClickListener(this);
    findViewById(R.id.delete).setOnClickListener(this);

    mAdd = findViewById(R.id.add_button);
    mCancel = findViewById(R.id.service_cancel);
    mCheckbox = findViewById(R.id.checkbox);
    mList = findViewById(R.id.list);
    mText = findViewById(R.id.info_text);
    mProgress = findViewById(R.id.progressBar);
    mAdd.setOnClickListener(this);
    mCancel.setOnClickListener(this);

    int columns = 3;
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(this);
    columns = pref.getInt(getString(R.string.pref_layout), columns);

    mAdapter = new FileAdapter(this, columns);
    mList.setOnTouchListener((view, event) -> {
      mAdapter.forwardTouch(event);
      return false;
    });
  }

  @Override
  public void onBackPressed()
  {
    if (AiDepth.cancelIfRunning(this))
      return; // optional AI depth (step 5): skip it, the post-processing goes on without it
    if (sSaving) {
      //the model is being moved into Documents: exiting now would leave it half-saved
      Toast.makeText(this, R.string.saving, Toast.LENGTH_SHORT).show();
      return;
    }
    if (mProgress.getVisibility() == View.VISIBLE) {
      System.exit(0);
    } else if (mAdapter.hasParent()) {
      mAdapter.toParent();
    } else if (mAdapter.getSelected() != null) {
      mAdapter.update();
    } else {
      moveTaskToBack(true);
    }
  }

  @Override
  public int getNavigationBarColor() {
        return Color.BLACK;
    }

  @Override
  public int getStatusBarColor() {
    return Color.argb(255, 48, 48, 48);
  }

  @Override
  protected void onPause()
  {
    ScanImporter.setOnFinished(null);
    super.onPause();
  }

  @Override
  protected void onResume()
  {
    super.onResume();
    //Settings > Import scans finished while the list is shown: show the new models
    ScanImporter.setOnFinished(() -> {
      if (mList.getVisibility() == View.VISIBLE) {
        mAdapter.update();
        mText.setText(R.string.no_data);
        mText.setVisibility(mAdapter.getCount() == 0 ? View.VISIBLE : View.GONE);
      }
    });
    mAdd.setVisibility(View.VISIBLE);
    mCancel.setVisibility(View.GONE);
    mProgress.setVisibility(View.GONE);

    int service = Service.getRunning(this);
    if (service > Service.SERVICE_NOT_RUNNING) {
      mAdd.setVisibility(View.GONE);
      mCancel.setVisibility(View.VISIBLE);
      mList.setVisibility(View.GONE);
      mText.setVisibility(View.VISIBLE);
      mText.setText("");
      new Thread(() -> {
        while(true) {
          try
          {
            Thread.sleep(1000);
          } catch (Exception e)
          {
            e.printStackTrace();
          }
          FileManager.this.runOnUiThread(() -> {
            if (Service.getMessage() == null)
              mText.setText(getString(R.string.failed));
            else
              mText.setText(getString(R.string.working) + "\n\n" + Service.getMessage());
          });
        }
      }).start();
    } else if (Service.getRunning(this) < Service.SERVICE_NOT_RUNNING)
    {
      showServiceError();
      service = Math.abs(Service.getRunning(this));
      mAdd.setVisibility(View.GONE);
      if (service != Service.SERVICE_SAVE) {
        mCancel.setVisibility(View.VISIBLE);
        mList.setVisibility(View.GONE);
        mText.setVisibility(View.VISIBLE);
      }
      boolean paused = service == Service.SERVICE_SAVE;
      int text = paused ? R.string.paused : R.string.finished;
      mText.setText(getString(text) + "\n" + getString(R.string.turn_off));
      if (service == Service.SERVICE_SAVE) {
        showProgress();
        startActivity(new Intent(this, Main.class));
      } else if ((service == Service.SERVICE_POSTPROCESS) || (service == Service.SERVICE_PHOTOGRAMMETRY)) {
        finishScanning();
      }
    } else
      setupPermissions();
  }

  public void refreshUI()
  {
    String link = "https://github.com/Zoryc/Parallax#privacy";
    String info = getString(R.string.info).replaceAll("\n", "<br>");
    info = info.replaceAll("#BEGIN#", "<a href=" + link + ">").replaceAll("#END#", "</a>");
    info = info.replaceAll("\"Models\"", "\"Documents/Parallax\"");

    AlertDialog d;
    String policyKey = "KEY_POLICY_ACCEPTED";
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(this);
    if (!pref.getBoolean(policyKey, false) && !Compatibility.isPlayStoreSupported(this)) {
      mAdd.setVisibility(View.GONE);
      mCancel.setVisibility(View.VISIBLE);
      mCheckbox.setVisibility(View.VISIBLE);
      mCheckbox.setOnCheckedChangeListener((buttonView, isChecked) -> mCancel.setBackgroundResource(isChecked ? R.drawable.background_button : R.drawable.background_button_selected));
      mList.setVisibility(View.GONE);
      mCancel.setBackgroundResource(R.drawable.background_button_selected);
      mCancel.setText(android.R.string.ok);
      mCancel.setOnClickListener(view -> {
        if (mCheckbox.isChecked()) {
          SharedPreferences.Editor e = pref.edit();
          e.putBoolean(policyKey, true);
          e.apply();
          refreshUI();
        }
      });
      mText.setText(Html.fromHtml(info, Html.FROM_HTML_MODE_LEGACY));
      mText.setOnClickListener(v -> openURL(FileManager.this, link));
      return;
    } else if (Initializator.isFirst() && Compatibility.isPlayStoreSupported(this)) {
      LayoutInflater inflater = (LayoutInflater)getSystemService(Context.LAYOUT_INFLATER_SERVICE);
      View view = inflater.inflate(R.layout.dialog_start, null);

      TextView text = view.findViewById(R.id.info);
      text.setText(Html.fromHtml(info, Html.FROM_HTML_MODE_LEGACY));
      text.setOnClickListener(v -> openURL(FileManager.this, link));

      AlertDialog.Builder dialog = new AlertDialog.Builder(this);
      dialog.setView(view);

      d = dialog.create();
      d.getWindow().setBackgroundDrawable(getDrawable(R.drawable.background_dialog));
      d.show();

      if (!Compatibility.isGoogleDepthSupported(this) && !Compatibility.hasToFSensor(this)) {
        d.findViewById(R.id.lowend_device).setVisibility(View.VISIBLE);
      }
    }

    long time = System.currentTimeMillis();
    mCancel.setVisibility(View.GONE);
    mCheckbox.setVisibility(View.GONE);
    mList.setVisibility(View.VISIBLE);
    mText.setOnClickListener(null);
    mText.setText(R.string.wait);
    mText.setVisibility(mAdapter.isEmpty() ? View.VISIBLE : View.GONE);
    new Thread(() -> {

      //update file structure
      //scans that could not be saved to Documents earlier: try again
      for (File dir : listUnsavedScans()) {
        File saved = saveUnsavedScan(dir);
        runOnUiThread(() -> Toast.makeText(this, saved != null ?
                getString(R.string.scan_saved_later) + " " + saved.getName() :
                getString(R.string.scan_not_saved), Toast.LENGTH_LONG).show());
      }

      Exporter.recoverBackups(new File(getScansPath()));
      if (!ScanImporter.isRunning())
        ScanImport.sweep(new File(getScansPath())); //an import killed half-way
      Exporter.makeStructure(getScansPath());

      //get list of files
      runOnUiThread(() -> {
        mAdapter.update();
        Log.d(TAG, "Listing files took " + (System.currentTimeMillis() - time) + "ms");

        mText.setText(R.string.no_data);
        mText.setVisibility(mAdapter.getCount() == 0 ? View.VISIBLE : View.GONE);
        mList.setAdapter(mAdapter);
        mAdd.setVisibility(View.VISIBLE);
        mProgress.setVisibility(View.GONE);

        mAdapter.notifyDataSetChanged();
        if (mAdapter.getCount() > 0) {
          mList.setSelection(0);
        }
      });
    }).start();
  }

  /**
   * Makes sure "Google Play Services for AR" is installed and up to date on phones
   * that support ARCore. Detection uses ArCoreApk, not the presence of the Play Store
   * (the APK is sideloaded from GitHub). Returns false while an install/update is in
   * progress; setupPermissions runs again from onResume when the user comes back.
   */
  private boolean checkArCoreInstalled() {
    if (!Compatibility.isArCoreSupported(this)) {
      // Phones without ARCore support use AR Engine if it applies (Huawei/Honor);
      // otherwise there is no AR back end: say so once, saved models still open.
      if (!Compatibility.shouldUseHuawei(this) && !sArCoreMessageShown) {
        sArCoreMessageShown = true;
        showArCoreMessage(R.string.arcore_unsupported);
      }
      return true;
    }
    try {
      ArCoreApk.InstallStatus status = ArCoreApk.getInstance().requestInstall(this, !mArCoreInstallRequested);
      if (status == ArCoreApk.InstallStatus.INSTALL_REQUESTED) {
        mArCoreInstallRequested = true;
        return false;
      }
      return true;
    } catch (Exception e) {
      // UnavailableUserDeclinedInstallationException, or no app store to install from
      // (UnavailableDeviceNotCompatibleException etc.).
      Log.e(TAG, "ARCore install/update not possible", e);
      mArCoreInstallRequested = false;
      if (!sArCoreMessageShown) {
        sArCoreMessageShown = true;
        boolean tooOld = Compatibility.getArCoreAvailability(this) == ArCoreApk.Availability.SUPPORTED_APK_TOO_OLD;
        showArCoreMessage(tooOld ? R.string.arcore_too_old : R.string.arcore_missing);
      }
      return true;
    }
  }

  private void showArCoreMessage(int message) {
    AlertDialog.Builder dialog = new AlertDialog.Builder(this);
    dialog.setTitle(R.string.app_name);
    dialog.setMessage(message);
    dialog.setPositiveButton(R.string.arcore_download, (d, which) ->
            openURL(this, "https://github.com/google-ar/arcore-android-sdk/releases/latest"));
    dialog.setNeutralButton(R.string.arcore_devices, (d, which) ->
            openURL(this, "https://developers.google.com/ar/devices"));
    dialog.setNegativeButton(android.R.string.ok, null);
    Dialog d = dialog.create();
    d.getWindow().setBackgroundDrawable(getDrawable(R.drawable.background_dialog));
    d.show();
  }

  protected void setupPermissions() {
    // ArCoreApk.checkAvailability can need up to ~2 s on a cold start: never wait for
    // it on the UI thread. Check in the background, then come back here. This must come
    // before the permission check below, which clears allowedToAskForPermissions: doing
    // it after showed "permissions required" instead of the system dialog on first launch.
    if (!Compatibility.isArCoreAvailabilityKnown()) {
      Compatibility.checkArCoreAvailabilityAsync(this, this::setupPermissions);
      return;
    }

    String[] permissions = {
            Manifest.permission.CAMERA,
            Manifest.permission.INTERNET
    };
    if (Build.VERSION.SDK_INT <= Build.VERSION_CODES.Q) {
      // Android 8-10: writing to Documents/Parallax needs the storage
      // permission, which was declared but never requested (saving failed there).
      permissions = new String[] {
              Manifest.permission.CAMERA,
              Manifest.permission.INTERNET,
              Manifest.permission.WRITE_EXTERNAL_STORAGE
      };
    }

    boolean ok = true;
    for (String s : permissions)
      if (checkSelfPermission(s) != PackageManager.PERMISSION_GRANTED)
        ok = false;

    if (!allowedToAskForPermissions && !ok) {
      mAdd.setVisibility(View.GONE);
      mCancel.setVisibility(View.VISIBLE);
      mList.setVisibility(View.GONE);
      mCancel.setText(android.R.string.ok);
      mCancel.setOnClickListener(view -> {
        allowedToAskForPermissions = true;
        setupPermissions();
      });
      mText.setText(R.string.permissions_required);
      return;
    } else {
      mAdd.setVisibility(View.VISIBLE);
      mList.setVisibility(View.VISIBLE);
      mCancel.setText(android.R.string.cancel);
      mCancel.setOnClickListener(this);
      mCancel.setVisibility(View.GONE);
      allowedToAskForPermissions = false;
    }

    if (!checkArCoreInstalled())
      return;

    long timestamp = System.currentTimeMillis();
    onPermissionFail = () -> {
      if (System.currentTimeMillis() - timestamp < 100) {
        Intent intent = new Intent(android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS);
        Uri uri = Uri.fromParts("package", getPackageName(), null);
        intent.setData(uri);
        startActivity(intent);
      }
    };
    onPermissionSuccess = () -> {
      if (Initializator.hasFileIntent()) {
        showProgress();

        new Thread(() -> {

          int index = 0;
          File path;
          do {
            index++;
            path = new File(getScansPath(), "Import_" + index + ".obj");
          } while (path.exists());
          path.mkdirs();

          boolean success = IO.unzip(path.getAbsolutePath() + "/", Initializator.getFile(FileManager.this));
          File finalPath = path;
          runOnUiThread(() -> {
            if (success) {
              Intent intent = new Intent(FileManager.this, Main.class);
              intent.putExtra(AbstractActivity.FILE_KEY, finalPath.getAbsolutePath());
              startActivity(intent);
            } else {
              refreshUI();
            }
          });
        }).start();
      } else {
        // only here: with a file intent the app goes straight to Main, which would
        // hide the dialog while the "asked once" flag is already set
        requestNotificationPermissionOnce();
        refreshUI();
      }
    };
    askForPermissions(permissions);
  }

  /**
   * Android 13+: the saving / post-processing foreground service shows a notification;
   * ask once for permission to post it. Saving works without it (the notification is
   * then only visible in the task manager).
   */
  private void requestNotificationPermissionOnce() {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU)
      return;
    if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) == PackageManager.PERMISSION_GRANTED)
      return;
    String key = "KEY_NOTIFICATION_PERMISSION_ASKED";
    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(this);
    if (pref.getBoolean(key, false))
      return;
    pref.edit().putBoolean(key, true).apply();
    requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, NOTIFICATION_PERMISSION_CODE);
  }

  /** Shows the native error the last save/post-processing job ended with, if any. */
  private void showServiceError() {
    String error = Service.takeError(this);
    if (error.isEmpty())
      return;
    // A toast, because the next screen (Main) usually opens right away.
    Toast.makeText(this, getString(R.string.native_error) + "\n" + error, Toast.LENGTH_LONG).show();
  }

  public void showProgress()
  {
    try {
      mAdd.setVisibility(View.GONE);
      mProgress.setVisibility(View.VISIBLE);
    } catch (Exception e) {
      e.printStackTrace();
    }
  }

  @Override
  public void onClick(View v) {
    int id = v.getId();

    if (id == R.id.delete) {
      mAdapter.deleteModel();
    } else if (id == R.id.position) {
      mAdapter.showPosition();
    } else if (id == R.id.rename) {
      mAdapter.rename();
    } else if (id == R.id.share) {
      mAdapter.shareModel();
    } else if (id == R.id.add_button) {
      SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(this);
      if (pref.getBoolean(getString(R.string.pref_gps), false)) {
        String[] permissions = {
                Manifest.permission.ACCESS_COARSE_LOCATION,
                Manifest.permission.ACCESS_FINE_LOCATION
        };
        onPermissionSuccess = this::startScanning;
        askForPermissions(permissions);
      } else {
        startScanning();
      }
    } else if (id == R.id.service_cancel) {
      if (AiDepth.cancelIfRunning(this))
        return; // optional AI depth (step 5): skip it, the post-processing goes on without it
      Service.reset(this);
      System.exit(0);
    } else if (id == R.id.settings) {
      startActivity(new Intent(this, Settings.class));
    }
  }


  private void startScanning()
  {
    if (Compatibility.isArCoreSupported(this) && !Compatibility.isArCoreInstalled(this)) {
      // ARCore missing or too old: ask again (or explain why it cannot be installed).
      mArCoreInstallRequested = false;
      sArCoreMessageShown = false;
      checkArCoreInstalled();
      return;
    }
    AlertDialog.Builder builder = new AlertDialog.Builder(this);
    builder.setView(R.layout.dialog_scan);
    Dialog dialog = builder.create();
    dialog.getWindow().setBackgroundDrawable(getDrawable(R.drawable.background_dialog));
    dialog.show();

    ArrayList<Drawable> icons = new ArrayList<>();
    ArrayList<String> values = new ArrayList<>();
    if (Compatibility.isARSupported(this)) {
      icons.add(getDrawable(R.drawable.ic_type_face));
      values.add(getString(R.string.mode_face));
      icons.add(getDrawable(R.drawable.ic_type_scan));
      values.add(getString(R.string.mode_realtime));
      if (isProVersion(this)) {
        icons.add(getDrawable(R.drawable.ic_type_dataset));
        values.add(getString(R.string.mode_dataset));
      }
    }

    SharedPreferences pref = PreferenceManager.getDefaultSharedPreferences(FileManager.this);
    ArrayAdapterWithIcons adapter = new ArrayAdapterWithIcons(this, values, icons);
    GridView list = dialog.findViewById(R.id.list);
    list.setAdapter(adapter);
    list.setOnTouchListener((v, event) -> event.getAction() == MotionEvent.ACTION_MOVE);
    list.setOnItemClickListener((adapterView, view, index, l) -> {
      dialog.dismiss();
      showProgress();

      String mode = values.get(index);
      SharedPreferences.Editor e = pref.edit();
      if (mode.compareTo(getString(R.string.mode_dataset)) == 0) {
        e.putBoolean(getString(R.string.pref_later), true);
        e.putString(getString(R.string.pref_mode), "realtime");
      } else if (mode.compareTo(getString(R.string.mode_face)) == 0) {
        e.putBoolean(getString(R.string.pref_later), false);
        e.putString(getString(R.string.pref_mode), "face");
      } else if (mode.compareTo(getString(R.string.mode_realtime)) == 0) {
        e.putBoolean(getString(R.string.pref_later), false);
        e.putString(getString(R.string.pref_mode), "realtime");
      }
      e.commit();

      startActivity(new Intent(FileManager.this, Main.class));
    });
  }

  private void finishScanning()
  {
    mCancel.setVisibility(View.GONE);
    showProgress();
    //a save that was interrupted (process killed) goes on under the name it started with
    String previous = Service.getSavingAs(this);
    final String filename = !previous.isEmpty() ? previous :
            new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
    Service.setSavingAs(this, filename);
    String text = getString(R.string.data_saved) + " " + filename;
    Toast.makeText(this, text, Toast.LENGTH_LONG).show();

    sSaving = true;
    new Thread(() -> {
      try {
        saveScan(filename);
      } finally {
        sSaving = false;
      }
    }).start();
  }

  /** finishScanning's work (off the UI thread). Runs again on the next start if the process
   *  was killed during it: the scan's state (link, keep-dataset flag) is cleared at the end,
   *  and Exporter.export resumes a model that was partly moved. */
  private void saveScan(String filename)
  {
    File file = new File(Service.getLink(FileManager.this));
    boolean keepDataset = Service.isKeepDataset(FileManager.this);
    boolean later = isPostProcessLaterOn(FileManager.this);
    File temp = new File(file.getParent());
    //the model file is moved last: if it is gone from the scan folder and in Documents under
    //this name, an interrupted earlier run saved it and only the dataset part is left to do
    String ext = file.getName().endsWith(Exporter.EXT_PLY) ? Exporter.EXT_PLY : Exporter.EXT_OBJ;
    File saved = new File(getScansPath(), filename + ext);
    boolean alreadySaved = !file.exists() && saved.isFile();
    File file2save = alreadySaved ? saved : Exporter.export(file, filename);

    if (file2save == null) {
      //nothing was deleted: keep the scan where the next scan does not remove it, and
      //save it again the next time the list opens (refreshUI); a dataset that is
      //already in Documents (post-process later) needs nothing
      if (!later)
        keepUnsavedScan(temp, (keepDataset ? "modeldataset:" : "model:") + file.getName());
      Service.reset(FileManager.this);
      runOnUiThread(() -> {
        Toast.makeText(this, R.string.scan_not_saved, Toast.LENGTH_LONG).show();
        refreshUI();
      });
      return;
    }
    if (alreadySaved)
      Log.w(TAG, file + " was saved before the app was stopped; finishing the rest");

    //remove temp dir, or keep it as a dataset when texturing failed
    if (!later) {
      if (!keepDataset)
        deleteRecursive(temp);
      else if (saveDataset(temp, filename) == null)
        keepUnsavedScan(temp, "dataset:" + filename);
    }
    if (keepDataset)
      runOnUiThread(() -> Toast.makeText(this, R.string.texturing_failed, Toast.LENGTH_LONG).show());

    //finish
    Service.reset(FileManager.this);
    Intent intent = new Intent(FileManager.this, Main.class);
    intent.putExtra(FILE_KEY, file2save.getAbsolutePath());
    runOnUiThread(this::showProgress);
    startActivity(intent);
  }

  public void setColumns(int count) {
    mList.setNumColumns(count);

    SharedPreferences.Editor e = PreferenceManager.getDefaultSharedPreferences(this).edit();
    e.putInt(getString(R.string.pref_layout), count);
    e.commit();
  }

  public void setOptions(int size) {
    boolean on = size > 0;
    mHeader.setVisibility(on ? View.INVISIBLE : View.VISIBLE);
    mOptions.setVisibility(on ? View.VISIBLE : View.GONE);

    if (on) {
      mName.setText(mAdapter.getSelected());
    }

    boolean more = size > 1;
    boolean ext = mAdapter.hasExtension();
    mPosition.setVisibility(!more && mAdapter.hasPosition() ? View.VISIBLE : View.GONE);
    mRename.setVisibility(!more ? View.VISIBLE : View.GONE);
    mShare.setVisibility(ext && !more ? View.VISIBLE : View.GONE);

    int background = Color.argb(128, 0, 153, 204);
    setWindow(on ? background : getStatusBarColor(), getNavigationBarColor());
  }
}
