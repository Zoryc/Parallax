package com.lvonasek.arcore3dscanner.ui;

import com.lvonasek.arcore3dscanner.main.Exporter;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;

/**
 * What Settings > "Import scans from another folder…" copies, independent of Android (the
 * Storage Access Framework side is in ScanImporter, the foreground service in ImportService).
 *
 * The picked folder is read the way FileAdapter shows Documents/Parallax:
 * - a folder named *.obj / *.ply / *.dataset is a model or a dataset: copied whole;
 * - a loose *.obj is copied with the .mtl, .mtl.png and textures it refers to, straight into a
 *   model folder (name.obj/name.obj, what Exporter.makeStructure would make of it); a loose *.ply
 *   becomes name.ply/name.ply;
 * - any other folder is a user folder (Rooms/, Cars/): read recursively and recreated in
 *   Documents/Parallax with the same structure, but only when it holds something to import;
 * - every other file is not imported: a .mtl or texture that no loose .obj refers to, a .glb
 *   on its own, position.txt (makeStructure files it with a model saved just now), anything else.
 * Hidden names (".x") are never imported.
 *
 * A model whose name already exists in the target folder is skipped, never merged or replaced.
 * Each model is copied into a hidden temporary folder at the top of Documents/Parallax
 * (".import-N.importing", never listed by FileAdapter) and renamed into place when complete,
 * so the file list never shows half a model and makeStructure never sees its loose files. The
 * originals are only read.
 */
public final class ScanImport {

  /** One entry of a folder being imported. */
  public static final class Entry {
    public final String id;
    public final String name;
    public final boolean dir;

    public Entry(String id, String name, boolean dir) {
      this.id = id;
      this.name = name;
      this.dir = dir;
    }
  }

  /** The folder being imported (SAF in the app, java.io in the JVM check). */
  public interface Source {
    List<Entry> list(String dirId) throws IOException;
    InputStream open(String fileId) throws IOException;
  }

  public interface Listener {
    /** Called before a model is copied and after each 1 MB copied (from the import thread). */
    void progress(ScanImport state, String name);
    boolean isCancelled();
  }

  public static final String TEMP_PREFIX = ".import-";
  public static final String TEMP_SUFFIX = ".importing";
  private static final int MAX_DEPTH = 16;

  public int imported, skipped, ignored, failed;
  public boolean cancelled;

  private final Source source;
  private final File root;
  private final Listener listener;
  private int tempIndex;

  private static final class Cancelled extends IOException {}

  public ScanImport(Source source, File root, Listener listener) {
    this.source = source;
    this.root = root;
    this.listener = listener;
  }

  /** Imports the folder {@code rootId} into {@code root}. Never throws. */
  public void run(String rootId) {
    try {
      importDir(rootId, root, 0);
    } catch (Cancelled e) {
      cancelled = true;
    }
  }

  /** True for a temporary folder of an import (also those of an earlier version, ".name.importing"). */
  public static boolean isTemp(String name) {
    return name.startsWith(".") && name.endsWith(TEMP_SUFFIX);
  }

  /** Removes the temporary folders an import killed half-way left in {@code root}. Only call
   *  when no import is running. */
  public static void sweep(File root) {
    File[] files = root.listFiles();
    if (files != null)
      for (File f : files)
        if (isTemp(f.getName()))
          delete(f);
  }

  private void importDir(String id, File dest, int depth) throws Cancelled {
    List<Entry> children;
    try {
      children = new ArrayList<>(source.list(id));
    } catch (IOException e) {
      e.printStackTrace();
      failed++;
      return;
    }
    children.sort(Comparator.comparing(e -> e.name == null ? "" : e.name));

    HashMap<String, Entry> files = new HashMap<>();
    for (Entry e : children)
      if (!e.dir && valid(e.name))
        files.put(e.name, e);

    HashSet<String> used = new HashSet<>();
    boolean looseObj = false;
    for (Entry e : children) {
      if (!valid(e.name))
        continue;
      if (e.dir) {
        if (!Exporter.isFolder(e.name)) //name.obj/, name.ply/, name.dataset/ (as FileAdapter lists them)
          importModel(e, dest, null, null);
        else if (depth < MAX_DEPTH)
          importDir(e.id, new File(dest, e.name), depth + 1);
        else
          ignored++;
      } else if (e.name.endsWith(Exporter.EXT_OBJ)) {
        looseObj = true;
        importModel(e, dest, files, used);
      } else if (e.name.endsWith(Exporter.EXT_PLY)) {
        importModel(e, dest, null, null);
      }
    }

    //loose files that are not a model and that no imported .obj uses
    for (Entry e : files.values()) {
      if (e.name.endsWith(Exporter.EXT_OBJ) || e.name.endsWith(Exporter.EXT_PLY))
        continue;
      if (used.contains(e.name) || e.name.equals("position.txt"))
        continue;
      //the .mtl and textures of a loose .obj that was skipped (already there) are not counted
      if (looseObj && isObjCompanion(e.name))
        continue;
      ignored++;
    }
  }

  /**
   * Copies one model into dest/name: a model or dataset folder (files == null and e.dir), a
   * loose .ply (files == null), or a loose .obj with the resources it refers to among files
   * (those are added to used).
   */
  private void importModel(Entry e, File dest, HashMap<String, Entry> files, HashSet<String> used) throws Cancelled {
    File target = new File(dest, e.name);
    if (target.exists()) {
      skipped++;
      return;
    }
    listener.progress(this, e.name);
    File temp = new File(root, TEMP_PREFIX + (tempIndex++) + TEMP_SUFFIX);
    delete(temp);
    try {
      if (e.dir) {
        copyDir(e.id, temp);
      } else {
        if (!temp.mkdirs())
          throw new IOException("cannot create " + temp);
        File model = new File(temp, e.name);
        copyFile(e.id, model);
        if (files != null) {
          //the .mtl first, then everything the .obj and the .mtl refer to
          String mtl = Exporter.getMtlResource(model.getAbsolutePath());
          if ((mtl != null) && valid(mtl) && files.containsKey(mtl)) {
            used.add(mtl);
            copyFile(files.get(mtl).id, new File(temp, mtl));
          }
          for (String r : Exporter.getObjResources(model)) {
            if (!valid(r) || r.equals(mtl) || r.equals(e.name) || !files.containsKey(r))
              continue;
            used.add(r);
            copyFile(files.get(r).id, new File(temp, r));
          }
        }
      }
      File parent = target.getParentFile();
      if ((parent != null) && !parent.isDirectory() && !parent.mkdirs())
        throw new IOException("cannot create " + parent);
      if (target.exists() || !temp.renameTo(target))
        throw new IOException("rename to " + target + " failed");
      imported++;
    } catch (Cancelled c) {
      delete(temp);
      throw c;
    } catch (Exception ex) {
      ex.printStackTrace();
      delete(temp);
      failed++;
    }
  }

  private void copyDir(String id, File dest) throws IOException {
    if (!dest.mkdirs() && !dest.isDirectory())
      throw new IOException("cannot create " + dest);
    for (Entry c : source.list(id)) {
      if ((c.name == null) || c.name.contains("/") || c.name.contains("\\") || c.name.equals(".") || c.name.equals(".."))
        continue;
      File f = new File(dest, c.name);
      if (c.dir)
        copyDir(c.id, f);
      else
        copyFile(c.id, f);
    }
  }

  private void copyFile(String id, File dest) throws IOException {
    try (InputStream in = source.open(id); OutputStream out = new FileOutputStream(dest)) {
      if (in == null)
        throw new IOException("cannot open " + id);
      byte[] buffer = new byte[1 << 16];
      long sinceReport = 0;
      int n;
      while ((n = in.read(buffer)) > 0) {
        if (listener.isCancelled())
          throw new Cancelled();
        out.write(buffer, 0, n);
        sinceReport += n;
        if (sinceReport >= (1 << 20)) {
          sinceReport = 0;
          listener.progress(this, null);
        }
      }
    }
  }

  /** A name that may be created in Documents/Parallax: not hidden, no path, not a leftover of
   *  the app's own (deleted or set-aside files). */
  private static boolean valid(String name) {
    return (name != null) && !name.isEmpty() && !name.startsWith(".") && !name.contains("/")
            && !name.contains("\\") && !name.contains(AbstractActivity.DELETE_POSTFIX);
  }

  private static boolean isObjCompanion(String name) {
    String lower = lower(name);
    return lower.endsWith(".mtl") || lower.endsWith(".png") || lower.endsWith(".jpg") || lower.endsWith(".jpeg");
  }

  private static String lower(String name) {
    return name.toLowerCase(Locale.US);
  }

  private static void delete(File f) {
    File[] children = f.isDirectory() ? f.listFiles() : null;
    if (children != null)
      for (File c : children)
        delete(c);
    if (f.exists() && !f.delete())
      System.err.println("ScanImport: cannot delete " + f);
  }
}
