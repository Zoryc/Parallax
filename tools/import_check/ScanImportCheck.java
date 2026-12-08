import com.lvonasek.arcore3dscanner.ui.ScanImport;

import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.stream.*;

/** JVM check of ScanImport (the logic of Settings > Import scans) on java.io folders. */
public class ScanImportCheck {
  static int failures = 0;

  static void check(boolean ok, String what) {
    System.out.println((ok ? "PASS " : "FAIL ") + what);
    if (!ok) failures++;
  }

  static void write(File f, String text) throws IOException {
    f.getParentFile().mkdirs();
    try (Writer w = new OutputStreamWriter(new FileOutputStream(f), "UTF-8")) { w.write(text); }
  }

  /** java.io source; ids are absolute paths; open of a name in failOpen throws. */
  static ScanImport.Source source(File root, Set<String> failOpen) {
    return new ScanImport.Source() {
      public List<ScanImport.Entry> list(String id) throws IOException {
        File dir = id == null ? root : new File(id);
        File[] fs = dir.listFiles();
        if (fs == null) throw new IOException("cannot list " + dir);
        List<ScanImport.Entry> out = new ArrayList<>();
        for (File f : fs) out.add(new ScanImport.Entry(f.getAbsolutePath(), f.getName(), f.isDirectory()));
        Collections.shuffle(out, new Random(1)); // SAF gives no order
        return out;
      }
      public InputStream open(String id) throws IOException {
        if (failOpen.contains(new File(id).getName())) throw new IOException("forced failure " + id);
        return new FileInputStream(id);
      }
    };
  }

  static ScanImport.Listener listener(int cancelAfterModels) {
    return new ScanImport.Listener() {
      int models = 0;
      public void progress(ScanImport s, String name) { if (name != null) models++; }
      public boolean isCancelled() { return cancelAfterModels > 0 && models >= cancelAfterModels; }
    };
  }

  static Set<String> tree(File root) throws IOException {
    try (Stream<Path> s = Files.walk(root.toPath())) {
      return s.filter(p -> !p.equals(root.toPath()))
              .map(p -> root.toPath().relativize(p).toString().replace('\\', '/'))
              .collect(Collectors.toCollection(TreeSet::new));
    }
  }

  public static void main(String[] args) throws Exception {
    File base = Files.createTempDirectory("scanimport").toFile();
    File src = new File(base, "src"), dst = new File(base, "dst");
    // folder model, loose obj with its resources + orphans, loose ply, dataset
    write(new File(src, "a.obj/a.obj"), "mtllib a.mtl\nv 0 0 0\n");
    write(new File(src, "a.obj/a.mtl"), "newmtl m\nmap_Kd a_0.png\n");
    write(new File(src, "a.obj/a_0.png"), "png");
    write(new File(src, "b.obj"), "mtllib b.mtl\nv 0 0 0\n");
    write(new File(src, "b.mtl"), "newmtl m\nmap_Kd b_0.png\nmap_Kd b_1.jpg\n");
    write(new File(src, "b_0.png"), "png0");
    write(new File(src, "b_1.jpg"), "jpg1");
    write(new File(src, "b.mtl.png"), "preview");
    write(new File(src, "orphan.mtl"), "newmtl x\n");
    write(new File(src, "stray.png"), "png");
    write(new File(src, "c.ply"), "ply\n");
    write(new File(src, "d.dataset/state.txt"), "1");
    write(new File(src, "d.dataset/00000.jpg"), "jpg");
    write(new File(src, "x.glb"), "glb");
    write(new File(src, "notes.txt"), "txt");
    write(new File(src, "position.txt"), "1 2");
    write(new File(src, ".hidden.obj/h.obj"), "v 0 0 0\n");
    write(new File(src, "e.obj/e.obj"), "v 0 0 0\n");
    // user folders
    write(new File(src, "Rooms/r.obj/r.obj"), "v 0 0 0\n");
    new File(src, "Rooms/Empty").mkdirs();
    write(new File(src, "Rooms/Nested/deep.ply/deep.ply"), "ply\n");
    write(new File(src, "Photos/a.jpg"), "jpg");
    write(new File(src, "Sub2/g.obj/g.obj"), "mtllib g.mtl\n");
    write(new File(src, "Sub2/g.mtl"), "newmtl stray\n");
    // target: one model already there, leftovers of killed imports, a set-aside backup
    write(new File(dst, "e.obj/e.obj"), "old\n");
    write(new File(dst, ".import-7.importing/half.obj"), "half");
    write(new File(dst, ".old.obj.importing/x"), "half");

    ScanImport.sweep(dst);
    check(!new File(dst, ".import-7.importing").exists() && !new File(dst, ".old.obj.importing").exists(),
            "sweep removes .import-N.importing and old-style .name.importing leftovers");

    ScanImport run = new ScanImport(source(src, Collections.emptySet()), dst, listener(0));
    run.run(null);
    Set<String> t = tree(dst);
    System.out.println("target: " + t);
    System.out.println("imported " + run.imported + " skipped " + run.skipped + " ignored " + run.ignored + " failed " + run.failed);
    check(t.contains("a.obj/a.obj") && t.contains("a.obj/a.mtl") && t.contains("a.obj/a_0.png"), "folder model copied whole");
    check(t.containsAll(Arrays.asList("b.obj/b.obj", "b.obj/b.mtl", "b.obj/b_0.png", "b.obj/b_1.jpg", "b.obj/b.mtl.png")),
            "loose .obj imported into b.obj/ with .mtl, .mtl.png and both textures");
    check(!t.contains("b.obj/orphan.mtl") && !t.contains("orphan.mtl") && !t.contains("stray.png") && !t.contains("b.obj/stray.png"),
            "orphan .mtl / texture not imported");
    check(t.contains("c.ply/c.ply"), "loose .ply imported as c.ply/c.ply");
    check(t.contains("d.dataset/state.txt") && t.contains("d.dataset/00000.jpg"), "dataset folder copied whole");
    check(!t.contains("x.glb") && !t.contains("notes.txt") && !t.contains("position.txt"), "glb / txt / position.txt not imported");
    check(t.stream().noneMatch(s -> s.contains("hidden")), "hidden entries not imported");
    check(readAll(new File(dst, "e.obj/e.obj")).equals("old\n"), "existing model kept, not replaced");
    check(t.contains("Rooms/r.obj/r.obj") && t.contains("Rooms/Nested/deep.ply/deep.ply"), "models in user folders imported with the folder structure");
    check(!t.contains("Rooms/Empty") && !t.contains("Photos"), "folders without models are not created");
    check(t.contains("Sub2/g.obj/g.obj") && !t.contains("Sub2/g.mtl") && !t.contains("Sub2/g.obj/g.mtl"), "loose .mtl next to a folder model not imported");
    check(t.stream().noneMatch(s -> s.contains(".importing")), "no temporary folder left");
    check(run.imported == 7 && run.skipped == 1 && run.ignored == 4 && run.failed == 0 && !run.cancelled,
            "counts: imported 7, skipped 1 (e.obj), ignored 4 (x.glb, notes.txt, Photos/a.jpg, Sub2/g.mtl), failed 0");

    // second run: everything is there
    ScanImport again = new ScanImport(source(src, Collections.emptySet()), dst, listener(0));
    again.run(null);
    check(again.imported == 0 && again.skipped == 8 && again.failed == 0 && tree(dst).equals(t), "second run: all 8 skipped, nothing changed");

    // forced failure of one texture: that model fails, nothing half-done, the rest goes on
    File dst2 = new File(base, "dst2");
    dst2.mkdirs();
    ScanImport f = new ScanImport(source(src, new HashSet<>(Collections.singletonList("b_1.jpg"))), dst2, listener(0));
    f.run(null);
    Set<String> t2 = tree(dst2);
    check(f.failed == 1 && f.imported == 7 && !t2.contains("b.obj") && t2.stream().noneMatch(s -> s.contains(".importing")),
            "a failed copy leaves no b.obj and no temp; the other 7 are imported (imported " + f.imported + ", failed " + f.failed + ")");

    // cancel during the 3rd model
    File dst3 = new File(base, "dst3");
    dst3.mkdirs();
    ScanImport c = new ScanImport(source(src, Collections.emptySet()), dst3, listener(3));
    c.run(null);
    Set<String> t3 = tree(dst3);
    System.out.println("after cancel: " + t3);
    check(c.cancelled && c.imported == 2 && t3.stream().noneMatch(s -> s.contains(".importing")),
            "cancel: stops, 2 imported, no temp left");

    System.out.println(failures == 0 ? "ALL PASS" : failures + " FAILED");
    System.exit(failures == 0 ? 0 : 1);
  }

  static String readAll(File f) throws IOException {
    return new String(Files.readAllBytes(f.toPath()), "UTF-8");
  }
}
