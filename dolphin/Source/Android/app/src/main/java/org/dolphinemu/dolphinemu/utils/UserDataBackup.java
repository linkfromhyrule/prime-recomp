// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.utils;

import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.function.BooleanSupplier;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * Prime Recomp: "Export User Data" and "Import User Data": a .zip of the whole user folder. An import deletes what is there, so it
 * takes only a complete backup made by this app. No Android classes: tools/save_import tests it on the PC.
 */
public final class UserDataBackup
{
  /** The first entry of a backup, and the last one: a backup without the last one is only a part */
  static final String START = "prime_recomp_backup_start.txt";
  static final String END = "prime_recomp_backup.txt";
  /** Version 0.1.0 wrote neither, but this log is there once a game was started */
  private static final String OLD_SIGN = "Logs/prime_recomp.txt";

  /** Compiled game code and what else is made from the disc: never in a backup, never taken from one, stays at an import */
  private static final String MADE_HERE = "PrimeRecomp";

  /** What the file system may need more than the files' sizes */
  private static final long SPARE = 64L << 20;

  public enum Kind
  {
    OWN,
    /** Of Dolphin or PrimeHack */
    OTHER_APP,
    NOT_A_BACKUP,
    /** Or only a part of one */
    DAMAGED
  }

  public static final class Check
  {
    public final Kind kind;
    /** Of all its files */
    public final long size;

    Check(Kind kind, long size)
    {
      this.kind = kind;
      this.size = size;
    }
  }

  private UserDataBackup()
  {
  }

  // ---- export

  /** false: cancelled, and what was written is only a part */
  public static boolean write(File userFolder, OutputStream out, String version, BooleanSupplier cancelled) throws IOException
  {
    try (ZipOutputStream zip = new ZipOutputStream(out))
    {
      final byte[] text = ("Prime Recomp " + version + "\n").getBytes(StandardCharsets.UTF_8);
      zip.putNextEntry(new ZipEntry(START));
      zip.write(text);
      if (!add(zip, userFolder, "", cancelled) || cancelled.getAsBoolean())
        return false;
      zip.putNextEntry(new ZipEntry(END));
      zip.write(text);
    }
    return true;
  }

  /** [path]: of the folder, in the backup, with a / at its end */
  private static boolean add(ZipOutputStream zip, File folder, String path, BooleanSupplier cancelled) throws IOException
  {
    final File[] children = folder.listFiles();
    if (children == null)
      throw new IOException("cannot list " + folder);
    if (children.length == 0 && !path.isEmpty())
      zip.putNextEntry(new ZipEntry(path));
    for (File child : children)
    {
      if (cancelled.getAsBoolean())
        return false;
      final String name = path + child.getName();
      if (!belongs(name))
        continue;
      if (child.isDirectory())
      {
        if (!add(zip, child, name + "/", cancelled))
          return false;
        continue;
      }
      try (InputStream in = new FileInputStream(child))
      {
        final ZipEntry entry = new ZipEntry(name);
        entry.setTime(child.lastModified());
        zip.putNextEntry(entry);
        final byte[] buffer = new byte[1 << 16];
        int n;
        while ((n = in.read(buffer)) != -1)
        {
          if (cancelled.getAsBoolean())
            return false;
          zip.write(buffer, 0, n);
        }
      }
    }
    return true;
  }

  // (names without regard to case: Android's shared storage has none)
  private static boolean belongs(String path)
  {
    final int slash = path.indexOf('/');
    final String top = slash < 0 ? path : path.substring(0, slash);
    return !top.equalsIgnoreCase(MADE_HERE) && !path.equalsIgnoreCase(START) && !path.equalsIgnoreCase(END);
  }

  // ---- import

  /** Reads all of it, so that a damaged one is known before anything is replaced */
  public static Check check(InputStream in) throws IOException
  {
    final Tail tail = new Tail(in);
    boolean dolphin = false;
    boolean start = false;
    boolean end = false;
    boolean old = false;
    long size = 0;
    try (ZipInputStream zip = new ZipInputStream(tail))
    {
      final byte[] buffer = new byte[1 << 16];
      ZipEntry e;
      while ((e = zip.getNextEntry()) != null)
      {
        final String name = clean(e.getName());
        dolphin |= name.equals("Config/Dolphin.ini");
        start |= name.equals(START);
        end |= name.equals(END);
        old |= name.equals(OLD_SIGN);
        int n;
        while ((n = zip.read(buffer)) != -1)
          size += n;
      }
      while (tail.read(buffer) != -1)
      {
      }
    }
    catch (ZipException | EOFException | IllegalArgumentException x)  // (the last: a name that is not text)
    {
      return new Check(Kind.DAMAGED, 0);
    }
    if (start && !end)
      return new Check(Kind.DAMAGED, 0);
    if (!dolphin)
      return new Check(Kind.NOT_A_BACKUP, 0);
    // (ZipInputStream sees nothing wrong with a file that was cut between two entries)
    if (!tail.isEndOfZip())
      return new Check(Kind.DAMAGED, 0);
    return new Check(start || old ? Kind.OWN : Kind.OTHER_APP, size);
  }

  /** Whether the files of a backup fit once the current ones are deleted */
  public static boolean fits(File userFolder, Check backup)
  {
    return backup.size + SPARE <= userFolder.getUsableSpace() + sizeOfReplaced(userFolder);
  }

  private static long sizeOfReplaced(File userFolder)
  {
    long size = 0;
    final File[] children = userFolder.listFiles();
    if (children != null)
    {
      for (File child : children)
        size += stays(child) ? 0 : sizeOf(child);
    }
    return size;
  }

  private static long sizeOf(File f)
  {
    final File[] children = f.listFiles();
    if (children == null)
      return f.length();
    long size = 0;
    for (File child : children)
      size += sizeOf(child);
    return size;
  }

  private static boolean stays(File child)
  {
    return child.getName().equalsIgnoreCase(MADE_HERE) || child.getName().equalsIgnoreCase(PrimeSave.BACKUPS);
  }

  /**
   * Replaces the user folder's files with those of a backup, after [check] and [fits]. The current save is kept with the earlier
   * ones, and those stay. [time]: as PrimeSave.backUp
   */
  public static void restore(File userFolder, InputStream in, String time) throws IOException
  {
    try (ZipInputStream zip = new ZipInputStream(in))
    {
      // (the first entry before anything is deleted: the file can still be read)
      ZipEntry e = zip.getNextEntry();
      if (e == null)
        throw new ZipException("empty");
      PrimeSave.backUp(userFolder, time);
      final File[] children = userFolder.listFiles();
      if (children == null)
        throw new IOException("cannot list " + userFolder);
      for (File child : children)
      {
        if (!stays(child))
          delete(child);
      }
      for (; e != null; e = zip.getNextEntry())
        unpack(userFolder, zip, e);
    }
  }

  private static void unpack(File userFolder, ZipInputStream zip, ZipEntry e) throws IOException
  {
    final String name = clean(e.getName());
    if (name.isEmpty() || !belongs(name))
      return;
    if (name.regionMatches(true, 0, PrimeSave.BACKUPS + "/", 0, PrimeSave.BACKUPS.length() + 1))
    {
      if (!e.isDirectory())
        PrimeSave.keep(userFolder, name.substring(PrimeSave.BACKUPS.length() + 1), zip);
      return;
    }
    final File to = new File(userFolder, name);
    final File folder = e.isDirectory() ? to : to.getParentFile();
    if (!folder.isDirectory() && !folder.mkdirs())
      throw new IOException("cannot make " + folder);
    if (e.isDirectory())
      return;
    try (OutputStream out = new FileOutputStream(to))
    {
      final byte[] buffer = new byte[1 << 16];
      int n;
      while ((n = zip.read(buffer)) != -1)
        out.write(buffer, 0, n);
    }
    if (e.getTime() > 0)
      to.setLastModified(e.getTime());
  }

  /** A path in the user folder, without . and empty parts. ZipException: it leads out of it */
  private static String clean(String path) throws ZipException
  {
    final StringBuilder s = new StringBuilder();
    for (String part : path.split("/"))
    {
      if (part.equals("..") || part.indexOf('\0') >= 0)
        throw new ZipException("path " + path);
      if (!part.isEmpty() && !part.equals("."))
        s.append(s.length() == 0 ? "" : "/").append(part);
    }
    return s.toString();
  }

  private static void delete(File f) throws IOException
  {
    final File[] children = f.listFiles();
    if (children != null)
    {
      for (File child : children)
        delete(child);
    }
    if (!f.delete())
      throw new IOException("cannot delete " + f);
  }

  /** Remembers the last bytes read: a complete .zip file without a comment ends with a record of this size */
  private static final class Tail extends FilterInputStream
  {
    private final byte[] last = new byte[22];

    Tail(InputStream in)
    {
      super(in);
    }

    @Override public int read() throws IOException
    {
      final byte[] one = new byte[1];
      return read(one, 0, 1) == -1 ? -1 : one[0] & 0xff;
    }

    @Override public int read(byte[] b, int off, int len) throws IOException
    {
      final int n = in.read(b, off, len);
      if (n > 0)
      {
        final int taken = Math.min(n, last.length);
        System.arraycopy(last, taken, last, 0, last.length - taken);
        System.arraycopy(b, off + n - taken, last, last.length - taken, taken);
      }
      return n;
    }

    @Override public long skip(long n) throws IOException
    {
      return Math.max(0, read(new byte[(int) Math.min(n, 1 << 16)], 0, (int) Math.min(n, 1 << 16)));
    }

    @Override public boolean markSupported()
    {
      return false;
    }

    boolean isEndOfZip()
    {
      return last[0] == 'P' && last[1] == 'K' && last[2] == 5 && last[3] == 6;
    }
  }
}
