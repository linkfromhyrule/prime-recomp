// SPDX-License-Identifier: GPL-2.0-or-later

package org.dolphinemu.dolphinemu.utils;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.SequenceInputStream;
import java.nio.ByteBuffer;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipInputStream;

import javax.crypto.Cipher;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * Prime Recomp: the Trilogy's save (all three games in one file, the same in Dolphin, PrimeHack and on a Wii), from the files a
 * player may have, and into the app's folder. No Android classes: tools/save_import tests
 * it on the PC.
 */
public final class PrimeSave
{
  /** In a user folder, and in the backups of one */
  public static final String PATH = "Wii/title/00010000/52334d45/data/save.bin";
  /** In a user folder: the saves that were replaced */
  public static final String BACKUPS = "SaveBackups";

  public enum Problem
  {
    /** Not a file with a save */
    NOT_A_SAVE,
    /** A save, but not of the Trilogy's American version */
    OTHER_GAME,
    /** Its checksum is wrong, or a part is missing */
    DAMAGED,
    /** A .zip file without a save of the Trilogy */
    NONE_IN_ZIP
  }

  public static final class SaveException extends IOException
  {
    public final Problem problem;

    SaveException(Problem problem)
    {
      super(problem.name());
      this.problem = problem;
    }
  }

  private static final int SIZE = 0x1c000;
  // The first word is the CRC-32 (without the final inversion) of what follows, up to here; the second one is always this
  private static final int CHECKED_END = 0x1980c;
  private static final int VERSION = 0x030d1624;

  private static final long TITLE = 0x0001000052334d45L;  // R3ME
  private static final int MAX_SIZE = 16 << 20;  // of a data.bin (the Trilogy's has 180 KB)

  // A Wii's exported save: Core/HW/WiiSave.cpp, WiiSaveStructs.h (key and constants: those of every Wii's SD card files)
  private static final int HEADER = 0xf0c0;
  private static final int BLOCK = 0x80;
  private static final byte[] SD_KEY = hex("ab01b9d8e1622b08afbad84dbfc2a55d");
  private static final byte[] SD_IV = hex("216712e6aa1f689f95c5a22324dc6a98");
  private static final byte[] MD5_BLANK = hex("0e65378199be4517ab06ec22451a5793");

  private PrimeSave()
  {
  }

  /** The save.bin in a save.bin, data.bin or .zip file. SaveException: there is none; other exceptions: it cannot be read */
  public static byte[] read(InputStream in) throws IOException
  {
    final byte[] start = readUpTo(in, 4);
    final InputStream all = new SequenceInputStream(new ByteArrayInputStream(start), in);
    if (isZip(start))
      return readZip(all);
    return fromFile(readUpTo(all, MAX_SIZE));
  }

  private static boolean isZip(byte[] d)
  {
    return d.length >= 4 && d[0] == 'P' && d[1] == 'K' && d[2] == 3 && d[3] == 4;
  }

  private static byte[] fromFile(byte[] file) throws SaveException
  {
    if (file.length == SIZE)
    {
      check(file);
      return file;
    }
    return fromDataBin(file);
  }

  private static void check(byte[] save) throws SaveException
  {
    final ByteBuffer b = ByteBuffer.wrap(save);
    if (b.getInt(4) != VERSION)
      throw new SaveException(Problem.NOT_A_SAVE);
    final CRC32 crc = new CRC32();
    crc.update(save, 4, CHECKED_END - 4);
    if (b.getInt(0) != ~(int) crc.getValue())
      throw new SaveException(Problem.DAMAGED);
  }

  private static byte[] fromDataBin(byte[] file) throws SaveException
  {
    if (file.length < HEADER + 2 * BLOCK)
      throw new SaveException(Problem.NOT_A_SAVE);
    final byte[] header = decrypt(file, 0, HEADER, SD_IV);
    final byte[] md5 = Arrays.copyOfRange(header, 14, 30);
    System.arraycopy(MD5_BLANK, 0, header, 14, 16);
    if (!Arrays.equals(md5, md5(header)))
      throw new SaveException(Problem.NOT_A_SAVE);
    if (ByteBuffer.wrap(header).getLong(0) != TITLE)
      throw new SaveException(Problem.OTHER_GAME);

    final ByteBuffer b = ByteBuffer.wrap(file);
    if (b.getInt(HEADER) != 0x70 || b.getInt(HEADER + 4) != 0x426b0001)
      throw new SaveException(Problem.DAMAGED);
    final int count = b.getInt(HEADER + 12);
    long at = HEADER + BLOCK;
    for (int i = 0; i < count; i++)
    {
      if (at + BLOCK > file.length || b.getInt((int) at) != 0x03adf17e)
        throw new SaveException(Problem.DAMAGED);
      final int entry = (int) at;
      final long size = b.getInt(entry + 4) & 0xffffffffL;
      at += BLOCK;
      if (file[entry + 10] != 1)  // a folder
        continue;
      final long stored = (size + 63) / 64 * 64;
      if (at + stored > file.length)
        throw new SaveException(Problem.DAMAGED);
      if (name(file, entry + 11).equals("save.bin"))
      {
        if (size != SIZE)
          throw new SaveException(Problem.DAMAGED);
        final byte[] iv = Arrays.copyOfRange(file, entry + 80, entry + 96);
        final byte[] save = decrypt(file, (int) at, SIZE, iv);
        check(save);
        return save;
      }
      at += stored;
    }
    throw new SaveException(Problem.DAMAGED);
  }

  private static String name(byte[] file, int at)
  {
    final StringBuilder s = new StringBuilder();
    for (int i = at; i < at + 0x40 && file[i] != 0; i++)
      s.append((char) (file[i] & 0xff));
    return s.toString();
  }

  /**
   * A backup of a Dolphin app's user folder ("Export User Data"), or a packed save. The folder says which game a save.bin is of:
   * one in another title's folder is not taken.
   */
  private static byte[] readZip(InputStream in) throws IOException
  {
    SaveException problem = null;
    byte[] loose = null;
    try (ZipInputStream zip = new ZipInputStream(in))
    {
      ZipEntry e;
      while ((e = zip.getNextEntry()) != null)
      {
        final String path = "/" + e.getName().replace('\\', '/');
        final boolean save = path.endsWith("/save.bin");
        if (e.isDirectory() || !save && !path.endsWith("/data.bin"))
          continue;
        final boolean ours = save && path.toLowerCase(java.util.Locale.ROOT).endsWith("/" + PATH.toLowerCase(java.util.Locale.ROOT));
        if (save && !ours && path.contains("/title/"))
          continue;
        try
        {
          final byte[] found = fromFile(readUpTo(zip, MAX_SIZE));
          if (ours)
            return found;
          if (loose == null)
            loose = found;
        }
        catch (SaveException x)
        {
          if (ours)
            throw x;
          if (problem == null || x.problem == Problem.DAMAGED)
            problem = x;
        }
      }
    }
    catch (ZipException | EOFException | IllegalArgumentException x)  // (the last: a name that is not text)
    {
      throw new SaveException(Problem.DAMAGED);
    }
    if (loose != null)
      return loose;
    throw problem != null && problem.problem != Problem.NOT_A_SAVE ? problem : new SaveException(Problem.NONE_IN_ZIP);
  }

  // ---- the app's own save

  public static File file(File userFolder)
  {
    return new File(userFolder, PATH);
  }

  /**
   * The game has made its own save files (it does at its first menu). Without its banner.bin it calls any save.bin corrupted, and
   * offers to delete it.
   */
  public static boolean gameHasStarted(File userFolder)
  {
    return new File(file(userFolder).getParentFile(), "banner.bin").isFile();
  }

  /** null: there is none */
  public static byte[] current(File userFolder) throws IOException
  {
    final File f = file(userFolder);
    if (!f.exists())
      return null;
    try (InputStream in = new FileInputStream(f))
    {
      return readUpTo(in, MAX_SIZE);
    }
  }

  /** The saves kept, newest first */
  public static List<File> backups(File userFolder)
  {
    final File[] files = new File(userFolder, BACKUPS).listFiles((d, n) -> n.startsWith("save-") && n.endsWith(".bin"));
    final List<File> list = files == null ? new ArrayList<>() : new ArrayList<>(Arrays.asList(files));
    list.sort((a, b) -> b.getName().compareTo(a.getName()));
    return list;
  }

  /** Keeps the current save, once, as the newest one. [time]: 2026-12-24_163000, for the name. null: there is no save */
  public static File backUp(File userFolder, String time) throws IOException
  {
    final byte[] now = current(userFolder);
    if (now == null)
      return null;
    final File kept = find(userFolder, now);
    if (kept != null && kept.getName().startsWith("save-" + time))
      return kept;
    final File f = freeName(userFolder, "save-" + time);
    if (kept != null)
      return kept.renameTo(f) ? f : kept;
    write(f, now, temporary(userFolder));
    return f;
  }

  /** Adds a kept save from a backup, unless it is here already. Never replaces one: it gets another name */
  static void keep(File userFolder, String name, InputStream in) throws IOException
  {
    if (name.contains("/") || !name.startsWith("save-") || !name.endsWith(".bin"))
      return;
    final byte[] save = readUpTo(in, MAX_SIZE);
    if (find(userFolder, save) == null)
      write(freeName(userFolder, name.substring(0, name.length() - 4)), save, temporary(userFolder));
  }

  private static File find(File userFolder, byte[] save) throws IOException
  {
    for (File f : backups(userFolder))
    {
      if (f.length() != save.length)
        continue;
      try (InputStream in = new FileInputStream(f))
      {
        if (Arrays.equals(readUpTo(in, MAX_SIZE), save))
          return f;
      }
    }
    return null;
  }

  private static File freeName(File userFolder, String name)
  {
    final File folder = new File(userFolder, BACKUPS);
    File f = new File(folder, name + ".bin");
    for (int i = 2; f.exists(); i++)
      f = new File(folder, name + "_" + i + ".bin");
    return f;
  }

  /** (not in the save's own folder: the game's file system lists what is there) */
  private static File temporary(File userFolder)
  {
    return new File(new File(userFolder, BACKUPS), "new.tmp");
  }

  /** Puts a save in place of the current one, which is kept. The game must not be running. As [backUp] */
  public static File install(File userFolder, byte[] save, String time) throws IOException
  {
    check(save);
    final File kept = backUp(userFolder, time);
    write(file(userFolder), save, temporary(userFolder));
    return kept;
  }

  /** The whole file or none of it */
  private static void write(File to, byte[] data, File temporary) throws IOException
  {
    for (File f : new File[]{to, temporary})
    {
      final File folder = f.getParentFile();
      if (!folder.isDirectory() && !folder.mkdirs() && !folder.isDirectory())
        throw new IOException("cannot make " + folder);
    }
    try
    {
      try (FileOutputStream out = new FileOutputStream(temporary))
      {
        out.write(data);
        out.getFD().sync();
      }
      // (atomic: it replaces the old file in one step. REPLACE_EXISTING deletes that first)
      java.nio.file.Files.move(temporary.toPath(), to.toPath(), java.nio.file.StandardCopyOption.ATOMIC_MOVE);
    }
    finally
    {
      temporary.delete();
    }
  }

  // ---- helpers

  private static byte[] readUpTo(InputStream in, int most) throws IOException
  {
    final ByteArrayOutputStream out = new ByteArrayOutputStream();
    final byte[] buffer = new byte[Math.min(most, 1 << 16)];
    int n;
    while (out.size() < most && (n = in.read(buffer, 0, Math.min(buffer.length, most - out.size()))) != -1)
      out.write(buffer, 0, n);
    return out.toByteArray();
  }

  private static byte[] decrypt(byte[] data, int at, int size, byte[] iv)
  {
    try
    {
      final Cipher aes = Cipher.getInstance("AES/CBC/NoPadding");
      aes.init(Cipher.DECRYPT_MODE, new SecretKeySpec(SD_KEY, "AES"), new IvParameterSpec(iv));
      return aes.doFinal(data, at, size);
    }
    catch (GeneralSecurityException e)
    {
      throw new IllegalStateException(e);
    }
  }

  private static byte[] md5(byte[] data)
  {
    try
    {
      return MessageDigest.getInstance("MD5").digest(data);
    }
    catch (GeneralSecurityException e)
    {
      throw new IllegalStateException(e);
    }
  }

  private static byte[] hex(String s)
  {
    final byte[] b = new byte[s.length() / 2];
    for (int i = 0; i < b.length; i++)
      b[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
    return b;
  }
}
