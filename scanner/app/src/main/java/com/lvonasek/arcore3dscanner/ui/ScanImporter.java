package com.lvonasek.arcore3dscanner.ui;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Environment;
import android.provider.DocumentsContract;
import android.util.Log;
import android.widget.Toast;

import com.lvonasek.arcore3dscanner.R;

import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Settings > "Import scans from another folder…": copies models from a folder the user picks
 * with the Storage Access Framework into Documents/Parallax.
 *
 * Parallax has its own applicationId, so under scoped storage (Android 11+) it cannot read the
 * files 3D Live Scanner (or an earlier Parallax install) wrote to Documents. A folder the user
 * picks in the system file picker can be read whoever created it. The originals are only read,
 * never changed or deleted. What is imported is decided in ScanImport; the copy runs in the
 * foreground service ImportService, so it goes on when the user leaves Settings or the app.
 */
public final class ScanImporter {

  public static final int REQUEST_CODE = 1990;
  private static final String TAG = "ScanImporter";
  private static final String EXTERNAL_STORAGE = "com.android.externalstorage.documents";
  private static final String[] COLUMNS = {
          DocumentsContract.Document.COLUMN_DOCUMENT_ID,
          DocumentsContract.Document.COLUMN_DISPLAY_NAME,
          DocumentsContract.Document.COLUMN_MIME_TYPE};

  /** Set from the folder pick until ImportService has finished: one import at a time. */
  static final AtomicBoolean RUNNING = new AtomicBoolean(false);
  /** Refreshes the file list when an import finishes (FileManager, while it is visible). */
  private static volatile Runnable sOnFinished;

  private ScanImporter() {}

  public static boolean isRunning() {
    return RUNNING.get();
  }

  public static void setOnFinished(Runnable onFinished) {
    sOnFinished = onFinished;
  }

  static void notifyFinished() {
    Runnable r = sOnFinished;
    if (r != null)
      r.run();
  }

  /** Opens the system folder picker, starting at Documents/3D Live Scanner where it exists. */
  public static void pickFolder(Activity activity) {
    if (isRunning()) {
      Toast.makeText(activity, R.string.import_scans_busy, Toast.LENGTH_LONG).show();
      return;
    }
    Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
    intent.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri(
            EXTERNAL_STORAGE, "primary:Documents/3D Live Scanner"));
    intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
    try {
      activity.startActivityForResult(intent, REQUEST_CODE);
    } catch (Exception e) {
      Log.e(TAG, "No folder picker", e);
      Toast.makeText(activity, R.string.import_scans_failed, Toast.LENGTH_LONG).show();
    }
  }

  /** Call from onActivityResult: starts ImportService for the picked folder. */
  public static void onActivityResult(Activity activity, int requestCode, int resultCode, Intent data) {
    if ((requestCode != REQUEST_CODE) || (resultCode != Activity.RESULT_OK) || (data == null) || (data.getData() == null))
      return;
    Uri tree = data.getData();
    if (isOwnFolder(tree)) {
      Toast.makeText(activity, R.string.import_scans_own_folder, Toast.LENGTH_LONG).show();
      return;
    }
    if (!RUNNING.compareAndSet(false, true)) {
      Toast.makeText(activity, R.string.import_scans_busy, Toast.LENGTH_LONG).show();
      return;
    }
    //the grant of the picker result ends with this activity: keep it until the import is done
    try {
      activity.getContentResolver().takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
    } catch (Exception e) {
      Log.w(TAG, "No persistable permission for " + tree, e);
    }
    try {
      Intent service = new Intent(activity, ImportService.class);
      service.setData(tree);
      service.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
      activity.startForegroundService(service);
      Toast.makeText(activity, R.string.import_scans_running, Toast.LENGTH_SHORT).show();
    } catch (Exception e) {
      Log.e(TAG, "Starting the import failed", e);
      releasePermission(activity.getContentResolver(), tree);
      RUNNING.set(false);
      Toast.makeText(activity, R.string.import_scans_not_started, Toast.LENGTH_LONG).show();
    }
  }

  static void releasePermission(ContentResolver resolver, Uri tree) {
    try {
      resolver.releasePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
    } catch (Exception e) {
      Log.w(TAG, "Releasing the permission for " + tree + " failed", e);
    }
  }

  /** Documents/Parallax itself or a folder inside it: importing it would copy scans into themselves. */
  private static boolean isOwnFolder(Uri tree) {
    try {
      if (!EXTERNAL_STORAGE.equals(tree.getAuthority()))
        return false;
      String id = DocumentsContract.getTreeDocumentId(tree).toLowerCase(Locale.US) + "/";
      String own = ("primary:" + Environment.DIRECTORY_DOCUMENTS
              + AbstractActivity.NEW_MODEL_DIRECTORY).toLowerCase(Locale.US); // primary:documents/parallax/
      return id.startsWith(own);
    } catch (Exception e) {
      return false;
    }
  }

  /** The picked folder, read through the Storage Access Framework (null = the folder itself). */
  static ScanImport.Source source(ContentResolver resolver, Uri tree) {
    return new ScanImport.Source() {
      @Override
      public List<ScanImport.Entry> list(String dirId) throws IOException {
        if (dirId == null)
          dirId = DocumentsContract.getTreeDocumentId(tree);
        ArrayList<ScanImport.Entry> out = new ArrayList<>();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, dirId);
        try (Cursor c = resolver.query(children, COLUMNS, null, null, null)) {
          if (c == null)
            throw new IOException("cannot list " + dirId);
          while (c.moveToNext())
            out.add(new ScanImport.Entry(c.getString(0), c.getString(1),
                    DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2))));
        } catch (SecurityException | IllegalArgumentException e) {
          throw new IOException(e);
        }
        return out;
      }

      @Override
      public InputStream open(String fileId) throws IOException {
        try {
          return resolver.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, fileId));
        } catch (SecurityException | IllegalArgumentException e) {
          throw new IOException(e);
        }
      }
    };
  }
}
