package com.lvonasek.utils;

import android.util.Log;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

public class IO {

    private static final int BUFFER_SIZE = 65536;
    private static final String TAG = "arcore_app";

    public static void copy(File src, File dst) {
        if (!copyFile(src, dst))
            Log.e(TAG, "Copying " + src + " to " + dst + " failed");
    }

    /** Copies one file; returns false (and removes a partial copy) on any error. */
    public static boolean copyFile(File src, File dst) {
        boolean ok = false;
        try (FileInputStream in = new FileInputStream(src);
             FileOutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[BUFFER_SIZE];
            int len;
            while ((len = in.read(buf)) > 0) {
                out.write(buf, 0, len);
            }
            out.getFD().sync();
            ok = true;
        } catch (Exception e) {
            e.printStackTrace();
        }
        if (!ok && dst.exists() && !dst.delete())
            Log.e(TAG, "Unable to remove the partial copy " + dst);
        return ok;
    }

    /** Set by the app in debug builds (debug.scanner.fail contains "move"): every move
     *  that has to copy fails after copying half of its files, to test the recovery. */
    public static volatile boolean failMovesForTest = false;

    /**
     * Moves a file or a directory tree. File.renameTo cannot move between the app-specific
     * storage (where the live dataset is) and Documents (a different mount on Android 11+),
     * so then everything is copied first and each copy checked (same length); the sources
     * are deleted only after every copy succeeded. On failure the copies made so far are
     * removed and the source is left complete. Returns false on failure.
     */
    public static boolean move(File src, File dst) {
        if (!src.exists())
            return false;
        if (!failMovesForTest && src.renameTo(dst))
            return true;
        boolean existed = dst.exists();
        java.util.ArrayList<File> copies = new java.util.ArrayList<>();
        if (!copyTree(src, dst, copies)) {
            Log.e(TAG, "Moving " + src + " to " + dst + " failed; the source is kept");
            for (int i = copies.size() - 1; i >= 0; i--)
                if (!copies.get(i).delete())
                    Log.w(TAG, "Unable to remove the partial copy " + copies.get(i));
            if (!existed && dst.isDirectory())
                deleteRecursive(dst);
            return false;
        }
        deleteRecursive(src);
        return true;
    }

    /** Copies src to dst (recursively), records every file or directory it creates. */
    private static boolean copyTree(File src, File dst, java.util.List<File> copies) {
        if (src.isDirectory()) {
            if (!dst.isDirectory()) {
                if (!dst.mkdirs())
                    return false;
                copies.add(dst);
            }
            File[] children = src.listFiles();
            if (children == null)
                return false;
            java.util.Arrays.sort(children);
            for (int i = 0; i < children.length; i++) {
                if (failMovesForTest && (i >= children.length / 2)) {
                    Log.e(TAG, "debug.scanner.fail move: failing at " + children[i]);
                    return false;
                }
                if (!copyTree(children[i], new File(dst, children[i].getName()), copies))
                    return false;
            }
            return true;
        }
        if (failMovesForTest) {
            Log.e(TAG, "debug.scanner.fail move: failing at " + src);
            return false;
        }
        if (!copyFile(src, dst))
            return false;
        copies.add(dst);
        if (dst.length() != src.length()) {
            Log.e(TAG, "Copy of " + src + " has " + dst.length() + " of " + src.length() + " bytes");
            return false;
        }
        return true;
    }

    public static void deleteRecursive(File fileOrDirectory) {
        try {
            if (fileOrDirectory.isDirectory())
                for (File child : fileOrDirectory.listFiles())
                    deleteRecursive(child);

            if (fileOrDirectory.delete())
                Log.d(TAG, fileOrDirectory + " deleted");
        } catch (Exception e) {
            e.printStackTrace();
        }
    }

    public static boolean unzip(String path, InputStream is) {
        try {
            String filename;
            ZipInputStream zis = new ZipInputStream(new BufferedInputStream(is));
            ZipEntry ze;
            byte[] buffer = new byte[BUFFER_SIZE];
            int count;

            while ((ze = zis.getNextEntry()) != null) {
                filename = ze.getName();

                //https://support.google.com/faqs/answer/9294009
                File file = new File(path, filename);
                String canonicalPath = file.getCanonicalPath();
                if (!canonicalPath.startsWith(path)) {
                    String canonical = canonicalPath.replace("/data/data/", "/data/user/0/");
                    if (!canonical.startsWith(path)) {
                        throw new SecurityException();
                    }
                }

                // Need to create directories if not exists, or
                // it will generate an Exception...
                if (ze.isDirectory()) {
                    if (file.mkdirs()) {
                        Log.d(TAG, "Directory" + file.getAbsolutePath() + " created");
                    }
                    continue;
                }

                if (!file.getParentFile().exists()) {
                    if (file.getParentFile().mkdirs()) {
                        Log.d(TAG, "Directory" + file.getAbsolutePath() + " created");
                    }
                }

                FileOutputStream fout = new FileOutputStream(file.getAbsolutePath());
                while ((count = zis.read(buffer)) != -1) {
                    fout.write(buffer, 0, count);
                }

                fout.close();
                zis.closeEntry();
            }
            zis.close();
        }
        catch(Exception e)
        {
            e.printStackTrace();
            return false;
        }
        return true;
    }

    public static void zip(List<String> files, String zip) throws Exception {
        try (ZipOutputStream out = new ZipOutputStream(new BufferedOutputStream(new FileOutputStream(zip))))
        {
            out.setMethod(ZipOutputStream.DEFLATED);
            out.setLevel(9);
            byte data[] = new byte[BUFFER_SIZE];
            for (String file : files)
            {
                FileInputStream fi = new FileInputStream(file);
                try (BufferedInputStream origin = new BufferedInputStream(fi, BUFFER_SIZE))
                {
                    ZipEntry entry = new ZipEntry(file.substring(file.lastIndexOf("/") + 1));
                    out.putNextEntry(entry);
                    int count;
                    while ((count = origin.read(data, 0, BUFFER_SIZE)) != -1)
                    {
                        out.write(data, 0, count);
                    }
                }
            }
        }
    }
}
