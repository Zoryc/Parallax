package com.lvonasek.arcore3dscanner.ui;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.util.Log;
import android.widget.Toast;

import com.lvonasek.arcore3dscanner.R;
import com.lvonasek.utils.IO;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Locale;

/**
 * Settings > "Import scans from another folder…": copies models from a folder the user picks
 * with the Storage Access Framework into Documents/Parallax.
 *
 * Parallax has its own applicationId, so under scoped storage (Android 11+) it cannot read the
 * files 3D Live Scanner (or an earlier Parallax install) wrote to Documents. A folder the user
 * picks in the system file picker can be read whoever created it. The originals are only read,
 * never changed or deleted.
 *
 * Top-level entries of the picked folder are imported when they look like a scan: folders or
 * files named *.obj / *.ply / *.glb / *.dataset, and the *.mtl / *.png / *.jpg files that go with
 * a loose .obj (FileManager's Exporter.makeStructure files those into a model folder later).
 * An entry whose name already exists in Documents/Parallax is skipped. Each entry is copied under
 * a hidden temporary name and renamed when complete, so a failed copy leaves nothing half-done.
 */
public final class ScanImporter {

  public static final int REQUEST_CODE = 1990;
  private static final String TAG = "ScanImporter";
  private static final String[] TYPES = {".obj", ".ply", ".glb", ".dataset", ".mtl", ".png", ".jpg"};
  private static final String[] COLUMNS = {
          DocumentsContract.Document.COLUMN_DOCUMENT_ID,
          DocumentsContract.Document.COLUMN_DISPLAY_NAME,
          DocumentsContract.Document.COLUMN_MIME_TYPE};

  private ScanImporter() {}

  /** Opens the system folder picker, starting at Documents/3D Live Scanner where it exists. */
  public static void pickFolder(Activity activity) {
    Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
    intent.putExtra(DocumentsContract.EXTRA_INITIAL_URI, DocumentsContract.buildDocumentUri(
            "com.android.externalstorage.documents", "primary:Documents/3D Live Scanner"));
    try {
      activity.startActivityForResult(intent, REQUEST_CODE);
    } catch (Exception e) {
      Log.e(TAG, "No folder picker", e);
      Toast.makeText(activity, R.string.import_scans_failed, Toast.LENGTH_LONG).show();
    }
  }

  /** Call from onActivityResult. Copies on a background thread and reports with a toast. */
  public static void onActivityResult(Activity activity, int requestCode, int resultCode, Intent data) {
    if ((requestCode != REQUEST_CODE) || (resultCode != Activity.RESULT_OK) || (data == null) || (data.getData() == null))
      return;
    final Uri tree = data.getData();
    final ContentResolver resolver = activity.getContentResolver();
    final File target = new File(AbstractActivity.getPath(false));
    Toast.makeText(activity, R.string.import_scans_running, Toast.LENGTH_SHORT).show();
    new Thread(() -> {
      int imported = 0, skipped = 0, failed = 0;
      // leftovers of an import that was killed half-way
      File[] old = target.listFiles((dir, name) -> name.startsWith(".") && name.endsWith(".importing"));
      if (old != null)
        for (File f : old)
          IO.deleteRecursive(f);
      try {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree));
        try (Cursor c = resolver.query(children, COLUMNS, null, null, null)) {
          while ((c != null) && c.moveToNext()) {
            String id = c.getString(0);
            String name = c.getString(1);
            boolean dir = DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2));
            if (!isScan(name))
              continue;
            File dest = new File(target, name);
            if (dest.exists()) {
              skipped++;
              continue;
            }
            File temp = new File(target, "." + name + ".importing");
            IO.deleteRecursive(temp);
            try {
              copy(resolver, tree, id, dir, temp);
              if (!temp.renameTo(dest))
                throw new IOException("rename to " + dest + " failed");
              imported++;
              Log.d(TAG, "Imported " + name);
            } catch (Exception e) {
              Log.e(TAG, "Import of " + name + " failed", e);
              IO.deleteRecursive(temp);
              failed++;
            }
          }
        }
      } catch (Exception e) {
        Log.e(TAG, "Reading " + tree + " failed", e);
        failed++;
      }
      final String msg = activity.getString(R.string.import_scans_result, imported, skipped, failed);
      activity.runOnUiThread(() -> Toast.makeText(activity, msg, Toast.LENGTH_LONG).show());
    }, "scan-import").start();
  }

  private static boolean isScan(String name) {
    if ((name == null) || name.startsWith(".") || name.contains("/"))
      return false;
    String lower = name.toLowerCase(Locale.US);
    for (String type : TYPES)
      if (lower.endsWith(type))
        return true;
    return false;
  }

  private static void copy(ContentResolver resolver, Uri tree, String id, boolean dir, File dest) throws IOException {
    if (!dir) {
      try (InputStream in = resolver.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, id));
           OutputStream out = new FileOutputStream(dest)) {
        if (in == null)
          throw new IOException("cannot open " + id);
        byte[] buffer = new byte[1 << 16];
        int n;
        while ((n = in.read(buffer)) > 0)
          out.write(buffer, 0, n);
      }
      return;
    }
    if (!dest.mkdirs() && !dest.isDirectory())
      throw new IOException("cannot create " + dest);
    Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
    try (Cursor c = resolver.query(children, COLUMNS, null, null, null)) {
      if (c == null)
        throw new IOException("cannot list " + id);
      while (c.moveToNext()) {
        String name = c.getString(1);
        if ((name == null) || name.contains("/") || name.equals(".") || name.equals(".."))
          continue;
        copy(resolver, tree, c.getString(0), DocumentsContract.Document.MIME_TYPE_DIR.equals(c.getString(2)), new File(dest, name));
      }
    }
  }
}
