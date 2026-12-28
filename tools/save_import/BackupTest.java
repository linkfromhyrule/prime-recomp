// Tests UserDataBackup (Export and Import User Data) on made-up user folders; PrimeSaveTest starts it
import org.dolphinemu.dolphinemu.utils.PrimeSave;
import org.dolphinemu.dolphinemu.utils.UserDataBackup;
import org.dolphinemu.dolphinemu.utils.UserDataBackup.Kind;

import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.zip.*;

public class BackupTest
{
  static final String START = "prime_recomp_backup_start.txt", END = "prime_recomp_backup.txt", INI = "Config/Dolphin.ini";

  static void is(String what, Object got, Object want) { PrimeSaveTest.is(what, got, want); }

  static void put(File user, String path, byte[] d) throws IOException
  {
    File f = new File(user, path);
    f.getParentFile().mkdirs();
    Files.write(f.toPath(), d);
  }

  /** path -> hash; folders without files: path/ -> 0 */
  static TreeMap<String, Integer> tree(File user) throws IOException
  {
    TreeMap<String, Integer> t = new TreeMap<>();
    try (var w = Files.walk(user.toPath()))
    {
      for (Path p : (Iterable<Path>) w::iterator)
      {
        String n = user.toPath().relativize(p).toString().replace('\\', '/');
        if (!Files.isDirectory(p)) t.put(n, Arrays.hashCode(Files.readAllBytes(p)));
        else if (p.toFile().list().length == 0) t.put(n + "/", 0);
      }
    }
    return t;
  }

  static File folder() throws IOException { return Files.createTempDirectory("userdata").toFile(); }

  static void remove(File f) throws IOException
  {
    try (var w = Files.walk(f.toPath())) { w.sorted(Comparator.reverseOrder()).forEach(p -> p.toFile().delete()); }
  }

  static byte[] export(File user) throws IOException
  {
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    is("export complete", UserDataBackup.write(user, out, "test", () -> false), true);
    return out.toByteArray();
  }

  static Kind kind(byte[] d) throws IOException { return UserDataBackup.check(PrimeSaveTest.slow(d)).kind; }

  static byte[] bytes(int n, int seed) { byte[] d = new byte[n]; new Random(seed).nextBytes(d); return d; }

  static List<String> names(byte[] zip) throws IOException
  {
    List<String> l = new ArrayList<>();
    try (ZipInputStream z = new ZipInputStream(new ByteArrayInputStream(zip))) { for (ZipEntry e; (e = z.getNextEntry()) != null;) l.add(e.getName()); }
    return l;
  }

  static File user(int seed) throws Exception
  {
    File u = folder();
    put(u, INI, ("seed " + seed).getBytes());
    put(u, "Logs/prime_recomp.txt", "log".getBytes());
    put(u, "Load/Textures/R3M/ünï côde.dds", bytes(300000, seed));
    put(u, "Load/Textures/R3M/empty.dds", new byte[0]);
    put(u, PrimeSave.PATH, PrimeSaveTest.save(seed));
    put(u, "PrimeRecomp/code/a.o", ("code " + seed).getBytes());
    new File(u, "Dump/Audio").mkdirs();
    return u;
  }

  static void run() throws Exception
  {
    // what a file is
    byte[] log = "log".getBytes(), ini = "x".getBytes();
    byte[] old = PrimeSaveTest.zip(INI, ini, "Logs/prime_recomp.txt", log);
    is("other app", kind(PrimeSaveTest.zip(INI, ini, "a", "b")), Kind.OTHER_APP);
    is("0.1.0", kind(old), Kind.OWN);
    is("0.1.0, exported again after a new one was imported", kind(PrimeSaveTest.zip(INI, ini, END, "", START, "", "Logs/prime_recomp.txt", log)), Kind.OWN);
    is("no end", kind(PrimeSaveTest.zip(START, "", INI, ini, "Logs/prime_recomp.txt", log)), Kind.DAMAGED);
    is("no end, nothing else", kind(PrimeSaveTest.zip(START, "")), Kind.DAMAGED);
    is("something else", kind(PrimeSaveTest.zip("a", "b")), Kind.NOT_A_BACKUP);
    is("no zip", kind(bytes(5000, 1)), Kind.NOT_A_BACKUP);
    is("empty", kind(new byte[0]), Kind.NOT_A_BACKUP);
    is("leads out", kind(PrimeSaveTest.zip(START, "", INI, ini, "a/../../x", "", END, "")), Kind.DAMAGED);
    int cut = 0;
    for (int n = 1; n < old.length; n++) if (kind(Arrays.copyOf(old, n)) == Kind.OWN) cut++;
    is("0.1.0 cut anywhere: never taken", cut, 0);

    // there and back
    File a = user(1), b = user(2);
    put(a, "SaveBackups/save-T0.bin", PrimeSaveTest.save(7));
    put(a, "SaveBackups/save-T1.bin", PrimeSaveTest.save(8));
    put(b, "SaveBackups/save-T0.bin", PrimeSaveTest.save(9));   // the same name, another save
    put(b, "SaveBackups/save-T5.bin", PrimeSaveTest.save(8));   // the same save, another name
    put(b, "Config/OnlyB.ini", ini);
    put(a, END, ini);                                           // left by 0.1.0
    byte[] z = export(a);
    List<String> names = names(z);
    is("start first", names.get(0), START);
    is("end last", names.get(names.size() - 1), END);
    is("one end", Collections.frequency(names, END), 1);
    is("no code in it", names.stream().anyMatch(n -> n.contains("PrimeRecomp")), false);
    UserDataBackup.Check c = UserDataBackup.check(PrimeSaveTest.slow(z));
    is("own", c.kind, Kind.OWN);
    is("fits", UserDataBackup.fits(b, c), true);
    int wrong = 0;
    for (int n = 1; n < z.length; n += 997) if (kind(Arrays.copyOf(z, n)) == Kind.OWN) wrong++;
    is("cut: never taken", wrong, 0);

    TreeMap<String, Integer> want = tree(a), before = tree(b);
    want.remove(END);
    want.keySet().removeIf(n -> n.startsWith("PrimeRecomp/") || n.startsWith("SaveBackups/"));
    UserDataBackup.restore(b, PrimeSaveTest.slow(z), "T9");
    TreeMap<String, Integer> got = tree(b);
    is("code stays", got.remove("PrimeRecomp/code/a.o"), before.get("PrimeRecomp/code/a.o"));
    is("kept saves", new TreeMap<>(got.subMap("SaveBackups/", "SaveBackups0")).toString(), new TreeMap<>(Map.of(
        "SaveBackups/save-T0.bin", before.get("SaveBackups/save-T0.bin"), "SaveBackups/save-T5.bin", before.get("SaveBackups/save-T5.bin"),
        "SaveBackups/save-T9.bin", before.get(PrimeSave.PATH), "SaveBackups/save-T0_2.bin", Arrays.hashCode(PrimeSaveTest.save(7)))).toString());
    got.keySet().removeIf(n -> n.startsWith("SaveBackups/"));
    is("all else as in the backup", got.toString(), want.toString());
    is("exports again", kind(export(b)), Kind.OWN);

    // code in a backup, in several spellings
    UserDataBackup.restore(b, PrimeSaveTest.slow(PrimeSaveTest.zip(START, "", INI, ini, "PrimeRecomp/code/a.o", "bad", "./primerecomp//code/b.o", "bad",
        "x/./y", "ok", "savebackups/save-T0.bin", "bad", "SaveBackups/sub/save-T0.bin", "bad", END, "")), "T10");
    got = tree(b);
    is("no foreign code", got.get("PrimeRecomp/code/a.o") + " " + got.get("PrimeRecomp/code/b.o"), before.get("PrimeRecomp/code/a.o") + " null");
    is("other files", got.get("x/y"), Arrays.hashCode("ok".getBytes()));
    is("kept save not replaced", got.get("SaveBackups/save-T0.bin"), before.get("SaveBackups/save-T0.bin"));
    remove(a);
    remove(b);
    more();
  }

  static void more() throws Exception
  {
    // a backup that ends in the middle: the save that was there is kept
    File b = user(3);
    int save = tree(b).get(PrimeSave.PATH);
    File d = user(4);
    byte[] z = export(d);
    remove(d);
    try { UserDataBackup.restore(b, PrimeSaveTest.slow(Arrays.copyOf(z, z.length / 2)), "T1"); is("cut: no error", true, false); }
    catch (IOException e) { is("cut: save kept", tree(b).get("SaveBackups/save-T1.bin"), save); }
    remove(b);

    // unreadable from the start: nothing is touched
    b = user(3);
    var before = tree(b);
    try { UserDataBackup.restore(b, new InputStream() { @Override public int read() throws IOException { throw new IOException("gone"); } }, "T1"); }
    catch (IOException e) { }
    is("unreadable: untouched", tree(b), before);

    // cancelled after every number of questions
    int asked = 0, taken = 0;
    for (int n = 0; ; n++, asked++)
    {
      int[] left = {n};
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      if (UserDataBackup.write(b, out, "t", () -> left[0]-- <= 0)) break;
      if (kind(out.toByteArray()) != Kind.DAMAGED) taken++;
    }
    is("cancelled anywhere: never taken", taken, 0);
    is("cancelled more than ten times", asked > 10, true);
    remove(b);
  }
}
