// Tests PrimeSave (the app's save import) and UserDataBackup (BackupTest.java) on the PC, with made-up saves; run.sh starts it. Arguments: real save.bin/data.bin files,
// or --install USERFOLDER FILE
import org.dolphinemu.dolphinemu.utils.PrimeSave;
import org.dolphinemu.dolphinemu.utils.PrimeSave.*;

import java.io.*;
import java.nio.ByteBuffer;
import java.nio.file.*;
import java.security.MessageDigest;
import java.util.*;
import java.util.zip.*;
import javax.crypto.Cipher;
import javax.crypto.spec.*;

public class PrimeSaveTest
{
  static int done, bad;

  static void is(String what, Object got, Object want)
  {
    done++;
    if (!Objects.equals(got, want)) { bad++; System.out.println("FAILED " + what + ": " + got + ", not " + want); }
  }

  static byte[] save(int seed)
  {
    byte[] d = new byte[0x1c000];
    new Random(seed).nextBytes(d);
    ByteBuffer b = ByteBuffer.wrap(d);
    b.putInt(4, 0x030d1624);
    CRC32 c = new CRC32();
    c.update(d, 4, 0x1980c - 4);
    b.putInt(0, ~(int) c.getValue());
    return d;
  }

  static byte[] enc(byte[] d, byte[] iv) throws Exception
  {
    Cipher c = Cipher.getInstance("AES/CBC/NoPadding");
    c.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(hex("ab01b9d8e1622b08afbad84dbfc2a55d"), "AES"), new IvParameterSpec(iv));
    return c.doFinal(d);
  }

  static byte[] hex(String s) { return HexFormat.of().parseHex(s); }

  static byte[] dataBin(long title, Object... files) throws Exception
  {
    ByteBuffer h = ByteBuffer.allocate(0xf0c0);
    h.putLong(title).putInt(0x72a0).put((byte) 0x34).put((byte) 0).put(hex("0e65378199be4517ab06ec22451a5793"));
    h.put(14, MessageDigest.getInstance("MD5").digest(h.array()));
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    out.write(enc(h.array(), hex("216712e6aa1f689f95c5a22324dc6a98")));
    ByteBuffer bk = ByteBuffer.allocate(0x80);
    bk.putInt(0x70).putInt(0x426b0001).putInt(1).putInt(files.length / 2);
    out.write(bk.array());
    for (int i = 0; i < files.length; i += 2)
    {
      byte[] d = (byte[]) files[i + 1], iv = new byte[16];
      iv[3] = 9;
      ByteBuffer f = ByteBuffer.allocate(0x80);
      f.putInt(0x03adf17e).putInt(d == null ? 0 : d.length).put((byte) 0x34).put((byte) 0).put((byte) (d == null ? 2 : 1));
      f.put(((String) files[i]).getBytes()).put(80, iv);
      out.write(f.array());
      if (d != null) out.write(enc(Arrays.copyOf(d, (d.length + 63) / 64 * 64), iv));
    }
    out.write(new byte[0x3c0]);
    return out.toByteArray();
  }

  static byte[] zip(Object... files) throws Exception
  {
    ByteArrayOutputStream out = new ByteArrayOutputStream();
    try (ZipOutputStream z = new ZipOutputStream(out))
    {
      for (int i = 0; i < files.length; i += 2)
      {
        z.putNextEntry(new ZipEntry((String) files[i]));
        z.write(files[i + 1] instanceof String s ? s.getBytes() : (byte[]) files[i + 1]);
      }
    }
    return out.toByteArray();
  }

  /** One byte at a time, as a slow provider may give them */
  static InputStream slow(byte[] d)
  {
    return new ByteArrayInputStream(d) { @Override public synchronized int read(byte[] b, int o, int n) { return super.read(b, o, Math.min(n, 1000)); } };
  }

  static Object read(byte[] d) throws IOException
  {
    try { return Arrays.hashCode(PrimeSave.read(slow(d))); }
    catch (SaveException e) { return e.problem; }
  }

  static byte[] flip(byte[] d, int at) { d = d.clone(); d[at] ^= 1; return d; }

  public static void main(String[] args) throws Exception
  {
    if (args.length == 3 && args[0].equals("--install"))  // user folder, file: what the app does
    {
      final File u = new File(args[1]);
      System.out.println("started before: " + PrimeSave.gameHasStarted(u) + ", kept: " + PrimeSave.install(u, PrimeSave.read(new FileInputStream(args[2])), "test"));
      return;
    }
    final long us = 0x0001000052334d45L;
    byte[] a = save(1), b = save(2);
    Object A = Arrays.hashCode(a);
    is("save.bin", read(a), A);
    is("save.bin, a bit wrong", read(flip(a, 5000)), Problem.DAMAGED);
    is("save.bin, other version", read(flip(a, 6)), Problem.NOT_A_SAVE);
    is("save.bin, cut", read(Arrays.copyOf(a, 100000)), Problem.NOT_A_SAVE);
    is("zeros of its size", read(new byte[0x1c000]), Problem.NOT_A_SAVE);
    is("empty", read(new byte[0]), Problem.NOT_A_SAVE);
    is("3 bytes", read(new byte[3]), Problem.NOT_A_SAVE);
    is("text", read("hello".repeat(40000).getBytes()), Problem.NOT_A_SAVE);
    byte[] d = dataBin(us, "sub", null, "other.bin", new byte[77], "save.bin", a);
    is("data.bin", read(d), A);
    is("data.bin, other game", read(dataBin(0x0001000052334d50L, "save.bin", a)), Problem.OTHER_GAME);
    is("data.bin, no save", read(dataBin(us, "x.bin", a)), Problem.DAMAGED);
    is("data.bin, short save", read(dataBin(us, "save.bin", new byte[64])), Problem.DAMAGED);
    is("data.bin, cut", read(Arrays.copyOf(d, 100000)), Problem.DAMAGED);
    is("data.bin, cut in the header", read(Arrays.copyOf(d, 5000)), Problem.NOT_A_SAVE);
    is("data.bin, wrong header", read(flip(d, 2000)), Problem.NOT_A_SAVE);
    is("data.bin, wrong save", read(flip(d, d.length - 0x3c0 - 60000)), Problem.DAMAGED);
    byte[] huge = d.clone();
    ByteBuffer.wrap(huge).putInt(0xf0c0 + 0x80 + 4, -1).putInt(0xf0c0 + 12, -1);
    is("data.bin, silly sizes", read(huge), Problem.DAMAGED);
    byte[] many = dataBin(us, "sub", null);
    ByteBuffer.wrap(many).putInt(0xf0c0 + 12, Integer.MAX_VALUE);
    is("data.bin, silly count", read(many), Problem.DAMAGED);

    String P = PrimeSave.PATH, pal = P.replace("52334d45", "52334d50");
    byte[] backup = zip("Config/Dolphin.ini", "[x]", pal, b, P, a, "GC/x", new byte[9]);
    is("backup", read(backup), A);
    is("backup in a folder", read(zip("dolphin-emu/" + P, a)), A);
    is("backup with a loose one before", read(zip("save.bin", b, P, a)), A);
    is("backup of the other region", read(zip("Config/Dolphin.ini", "", pal, a)), Problem.NONE_IN_ZIP);
    is("backup, damaged save", read(zip(P, flip(a, 9000), "save.bin", b)), Problem.DAMAGED);
    is("zipped save.bin", read(zip("save.bin", a)), A);
    is("zipped data.bin", read(zip("private/wii/title/R3ME/data.bin", d)), A);
    is("zipped data.bin of two games", read(zip("private/wii/title/RSPE/data.bin", dataBin(5, "s", b), "private/wii/title/R3ME/data.bin", d)), A);
    is("zipped data.bin, other game", read(zip("data.bin", dataBin(5, "save.bin", a))), Problem.OTHER_GAME);
    is("zip without", read(zip("a.txt", "x")), Problem.NONE_IN_ZIP);
    is("zip, cut", read(Arrays.copyOf(backup, 60000)), Problem.DAMAGED);

    File user = Files.createTempDirectory("primesave").toFile(), f = PrimeSave.file(user);
    is("not started", PrimeSave.gameHasStarted(user), false);
    is("none yet", PrimeSave.current(user), null);
    is("first: nothing kept", PrimeSave.install(user, a, "T1"), null);
    is("first", Arrays.equals(Files.readAllBytes(f.toPath()), a), true);
    File kept = PrimeSave.install(user, b, "T2");
    is("kept", kept.getName(), "save-T2.bin");
    is("kept data", Arrays.equals(Files.readAllBytes(kept.toPath()), a), true);
    is("second", Arrays.equals(PrimeSave.current(user), b), true);
    is("back: b kept, same time", PrimeSave.install(user, PrimeSave.read(new FileInputStream(kept)), "T2").getName(), "save-T2_2.bin");
    is("a not kept twice, now the newest", PrimeSave.install(user, b, "T3").getName(), "save-T3.bin");
    is("two kept, newest first", PrimeSave.backups(user).stream().map(File::getName).toList(), List.of("save-T3.bin", "save-T2_2.bin"));
    try { PrimeSave.install(user, flip(a, 9), "T4"); is("damaged refused", false, true); }
    catch (SaveException e) { is("damaged refused", Arrays.equals(PrimeSave.current(user), b), true); }
    is("nothing else in the save's folder", List.of(f.getParentFile().list()), List.of("save.bin"));
    is("no rest", new File(user, PrimeSave.BACKUPS).list().length, 2);
    try (var w = Files.walk(user.toPath())) { w.sorted(Comparator.reverseOrder()).forEach(p -> p.toFile().delete()); }

    BackupTest.run();

    for (String s : args)
    {
      Object r;
      try (InputStream in = new FileInputStream(s)) { r = HexFormat.of().formatHex(MessageDigest.getInstance("MD5").digest(PrimeSave.read(in))); }
      catch (SaveException e) { r = e.problem; }
      System.out.println(r + "  " + s);
    }
    System.out.println(done + " checks, " + bad + " failed");
    System.exit(bad == 0 ? 0 : 1);
  }
}
