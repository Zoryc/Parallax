package com.lvonasek.arcore3dscanner.main;

import android.util.Log;

import com.lvonasek.arcore3dscanner.ui.AbstractActivity;
import com.lvonasek.utils.IO;

import java.io.File;
import java.io.FileInputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.Scanner;

public class Exporter
{
  public static final String[] FILE_EXT = {".dataset", ".obj", ".ply"};
  public static final String EXT_DATASET = FILE_EXT[0];
  public static final String EXT_OBJ = FILE_EXT[1];
  public static final String EXT_PLY = FILE_EXT[2];
  /** glTF binary export of an OBJ model, kept inside the model's folder (not a model type). */
  public static final String EXT_GLB = ".glb";

  public static final int EXPORT_TYPE_FLOORPLAN = -100;
  public static final int EXPORT_TYPE_POINTCLOUD = -200;

  public static String compressModel(File model2share) {
    ArrayList<String> filesToZip = new ArrayList<>();
    boolean objModel = model2share.getName().endsWith(EXT_OBJ);
    for (String s : model2share.list()) {
      File f = new File(model2share, s);
      if (f.isDirectory()) {
        continue;
      }
      //an export that was interrupted (MeshFormats writes name.tmp and renames it)
      if (s.endsWith(".tmp")) {
        if (f.delete())
          Log.d(AbstractActivity.TAG, "Stale " + f + " deleted");
        continue;
      }
      //the .glb/.ply exports of an OBJ model are shared on their own, not in its zip
      if (objModel && (s.endsWith(EXT_GLB) || s.endsWith(EXT_PLY))) {
        continue;
      }
      filesToZip.add(f.getAbsolutePath());
    }

    File zipFile = new File(AbstractActivity.getTempPath(), "upload.scan.zip");
    if (zipFile.exists())
      zipFile.delete();
    String zipOutput = zipFile.getAbsolutePath();
    try {
      IO.zip(filesToZip, zipOutput);
    } catch (Exception e) {
      e.printStackTrace();
    }
    return zipOutput;
  }

  /**
   * Moves a finished model (with its .mtl and textures) from the live dataset into
   * Documents/3D Live Scanner as filename.obj (or .ply). Returns the saved model, or null
   * if any file could not be moved: then the files already moved are moved back, so the
   * model stays complete in its source folder and the caller must not delete that folder.
   *
   * Overwriting a model of the same name: its files (and any other file a new one would
   * replace) are first renamed aside in Documents, restored if the export fails and deleted
   * only after every new file is in place, so a failed export never loses the old model.
   *
   * An export that was interrupted (the process killed after some resources were moved, the
   * .obj is moved last) is resumed by the next call: a resource that is no longer in the
   * source folder but already in Documents counts as moved and is kept, and the .mtl is read
   * from whichever of the two folders has it, so its textures are still found and moved.
   */
  public static synchronized File export(File file, String filename) {
    File file2save = null;
    File folder = new File(AbstractActivity.getPath(false));
    ArrayList<File[]> moves = new ArrayList<>();
    LinkedHashSet<File> replaced = new LinkedHashSet<>();

    if (file.getAbsolutePath().endsWith(Exporter.EXT_OBJ)) {
      file2save = new File(folder, filename + Exporter.EXT_OBJ);

      ArrayList<String> resources = Exporter.getObjResources(file.getAbsoluteFile(), folder);
      for (String s : resources)
        moves.add(new File[] {new File(file.getParent(), s), new File(folder, s)});
      moves.add(new File[] {file, file2save});

      //old model of the same name: all its files are replaced, except the ones this model
      //already moved there in an interrupted export (same name, source gone)
      try {
        if (file2save.isFile())
          for (String s : Exporter.getObjResources(file2save, null))
            if (!resources.contains(s) || new File(file.getParent(), s).exists())
              replaced.add(new File(folder, s));
      } catch (Exception e) {
        e.printStackTrace();
      }
    } else if (file.getAbsolutePath().endsWith(Exporter.EXT_PLY)) {
      file2save = new File(folder, filename + Exporter.EXT_PLY);
      moves.add(new File[] {file, file2save});
    }
    if (file2save == null)
      return null;
    //a destination is replaced only by a file that is still to be moved
    for (File[] m : moves)
      if (m[0].exists())
        replaced.add(m[1]);

    //overwrite: rename the files that will be replaced aside (same folder), all or nothing
    ArrayList<File[]> backups = new ArrayList<>();
    for (File f : replaced) {
      if (!f.exists())
        continue;
      //f may be a folder: an old model of this name after makeStructure (<name>.obj/)
      File backup = new File(f.getParentFile(), "." + f.getName() + BACKUP_POSTFIX);
      if (backup.exists())
        IO.deleteRecursive(backup);
      if (!f.renameTo(backup)) {
        Log.e(AbstractActivity.TAG, "Unable to set " + f + " aside, the model is not saved");
        restoreBackups(backups);
        return null;
      }
      backups.add(new File[] {f, backup});
    }

    //move file from temp (app-specific storage) into Documents, all or nothing
    ArrayList<File[]> done = new ArrayList<>();
    for (File[] m : moves) {
      if (!m[0].exists() && !m[0].equals(file)) {
        if (m[1].exists())
          Log.i(AbstractActivity.TAG, "Model resource " + m[1] + " already saved (interrupted export)");
        else
          Log.w(AbstractActivity.TAG, "Missing model resource " + m[0]); //e.g. an optional .mtl.png
        continue;
      }
      if (IO.move(m[0], m[1])) {
        Log.d(AbstractActivity.TAG, "File " + m[1] + " saved");
        done.add(m);
        if (killDuringExportForTest && (done.size() == Math.max(1, moves.size() / 2))) {
          Log.e(AbstractActivity.TAG, "debug.scanner.fail killexport: killing the process after " + done.size() + " of " + moves.size() + " files");
          android.os.Process.killProcess(android.os.Process.myPid());
        }
        continue;
      }
      Log.e(AbstractActivity.TAG, "Saving " + m[1] + " failed, moving the model back");
      for (int i = done.size() - 1; i >= 0; i--)
        if (!IO.move(done.get(i)[1], done.get(i)[0]))
          Log.e(AbstractActivity.TAG, "Unable to move " + done.get(i)[1] + " back");
      restoreBackups(backups);
      return null;
    }

    //every new file is in place: the old ones can go
    for (File[] b : backups) {
      IO.deleteRecursive(b[1]);
      if (b[1].exists())
        Log.w(AbstractActivity.TAG, "Unable to remove " + b[1]);
      else
        Log.d(AbstractActivity.TAG, "Old " + b[0] + " replaced");
    }

    //copy GPS file
    File gpsFile = new File(file.getParent(), "position.txt");
    if (gpsFile.exists()) {
      File newGPS = new File(folder, "position.txt");
      if (newGPS.exists()) {
        newGPS.delete();
      }
      IO.copy(gpsFile, newGPS);
    }

    return file2save;
  }

  /** Set by the app in debug builds (debug.scanner.fail contains "killexport"): export() kills
   *  the process after half of the model's files are moved, to test the resumed export. */
  public static volatile boolean killDuringExportForTest = false;

  /** Suffix of an old model file set aside while a model of the same name is saved. */
  private static final String BACKUP_POSTFIX = ".replaced";

  /** True for a file or folder export() set aside (".<name>.replaced"): never listed. */
  public static boolean isBackup(String name) {
    return name.startsWith(".") && name.endsWith(BACKUP_POSTFIX);
  }

  /**
   * Files export() set aside and left behind because the process was killed during an
   * export: each goes back to its name if that is free (the export did not finish), else it
   * is deleted (the new file is in place). Run before the file list is read.
   */
  public static synchronized void recoverBackups(File folder) {
    File[] files = folder.listFiles();
    if (files == null)
      return;
    for (File backup : files) {
      String name = backup.getName();
      if (!isBackup(name) || (name.length() <= 1 + BACKUP_POSTFIX.length()))
        continue;
      File original = new File(folder, name.substring(1, name.length() - BACKUP_POSTFIX.length()));
      if (!original.exists() && backup.renameTo(original)) {
        Log.w(AbstractActivity.TAG, "Interrupted export: " + original + " restored");
      } else {
        IO.deleteRecursive(backup);
        Log.w(AbstractActivity.TAG, "Interrupted export: " + backup + " removed");
      }
    }
  }

  /** Puts the files export() set aside back (newest first). */
  private static void restoreBackups(ArrayList<File[]> backups) {
    for (int i = backups.size() - 1; i >= 0; i--) {
      File original = backups.get(i)[0], backup = backups.get(i)[1];
      if (original.exists())
        Log.e(AbstractActivity.TAG, "Unable to restore " + original + ": it exists, the old file stays in " + backup);
      else if (!backup.renameTo(original))
        Log.e(AbstractActivity.TAG, "Unable to restore " + original + " from " + backup);
      else
        Log.d(AbstractActivity.TAG, "Old " + original + " restored");
    }
  }

  public static boolean isFolder(String s) {
    for (String ext : Exporter.FILE_EXT) {
      if (s.endsWith(ext)) {
        return false;
      }
    }
    return true;
  }

  public static int getModelType(String filename) {
    for(int i = 0; i < FILE_EXT.length; i++) {
      int begin = filename.length() - FILE_EXT[i].length();
      if (begin >= 0)
        if (filename.substring(begin).contains(FILE_EXT[i]))
          return i;
    }
    return -1;
  }

  public static String getMtlResource(String obj)
  {
    //closed on every path: an open file cannot be renamed on some file systems (export())
    try (Scanner sc = new Scanner(new FileInputStream(obj)))
    {
      while(sc.hasNext()) {
        String line = sc.nextLine();
        if (line.startsWith("mtllib")) {
          return line.substring(7);
        }
      }
    } catch (Exception e)
    {
      e.printStackTrace();
    }
    return null;
  }

  public static ArrayList<String> getObjResources(File file)
  {
    return getObjResources(file, null);
  }

  /**
   * The files an .obj refers to (its .mtl, .mtl.png and textures), by name. The .mtl is read
   * next to the .obj, or else in otherFolder (where an interrupted export already moved it).
   */
  public static ArrayList<String> getObjResources(File file, File otherFolder)
  {
    HashSet<String> files = new HashSet<>();
    ArrayList<String> output = new ArrayList<>();
    String mtlLib = getMtlResource(file.getAbsolutePath());
    if (mtlLib != null) {
      output.add(mtlLib);
      output.add(mtlLib + ".png");
      File mtlFile = new File(file.getParent(), mtlLib);
      if (!mtlFile.exists() && (otherFolder != null) && new File(otherFolder, mtlLib).exists())
        mtlFile = new File(otherFolder, mtlLib);
      mtlLib = mtlFile.getPath();
      try (Scanner sc = new Scanner(new FileInputStream(mtlLib)))
      {
        while(sc.hasNext()) {
          String line = sc.nextLine();
          if (line.startsWith("map_") || line.startsWith("norm")) {
            String filename = line.substring(line.indexOf(" ") + 1);
            if (!files.contains(filename)) {
              files.add(filename);
              output.add(filename);
            }
          }
        }
      } catch (Exception e)
      {
        e.printStackTrace();
      }
    }
    return output;
  }

  public static void makeStructure(String path) {
    //get list of files
    ArrayList<String> files = AbstractActivity.listFiles(new File(path));
    if (files.isEmpty())
      return;
    Collections.sort(files, String::compareTo);
    ArrayList<String> models = new ArrayList<>();
    for(String s : files)
      if(new File(s).isFile())
        if(getModelType(s) >= 0)
          models.add(s);

    //restructure models
    for (String s : models) {

      //create temp folder
      File temp = new File(path, "temp");
      if (temp.exists())
        AbstractActivity.deleteRecursive(temp);
      temp.mkdir();

      //get model files
      ArrayList<String> res = new ArrayList<>();
      File gpsFile = new File(path, "position.txt");
      if (gpsFile.exists())
        res.add(gpsFile.getName());
      if (Exporter.FILE_EXT[getModelType(s)].compareTo(Exporter.EXT_OBJ) == 0) {
        res.addAll(getObjResources(new File(s)));
      }
      res.add(new File(s).getName());

      //restructure
      for (String r : res) {
        File f = new File(path, r);
        if (f.exists())
          f.renameTo(new File(temp, r));
      }
      temp.renameTo(new File(s));
    }
  }
}
