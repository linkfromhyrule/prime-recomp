// ETC2 RGB encoder for the room pictures (smooth gradients: the planar mode matters). java Etc.java IMGDIR OUTDIR
import java.awt.image.BufferedImage; import java.io.*; import java.nio.file.*; import java.util.*; import java.util.stream.*; import javax.imageio.ImageIO;
public class Etc {
  static final int[][] T = {{2,8},{5,17},{9,29},{13,42},{18,60},{24,80},{33,106},{47,183}};
  static int cl(int v) { return v < 0 ? 0 : Math.min(v, 255); }
  static int x4(int v) { return v * 17; } static int x5(int v) { return v << 3 | v >> 2; } static int x6(int v) { return v << 2 | v >> 4; } static int x7(int v) { return v << 1 | v >> 6; }
  // one half block with base colour c: [error, table, selector bits for pixels 0..15]
  static long[] half(int[] p, int[] ids, int r, int g, int b) {
    long best = Long.MAX_VALUE, bt = 0, bs = 0;
    for (int t = 0; t < 8; t++) { long e = 0, s = 0;
      for (int i : ids) { int bm = 0; long be = Long.MAX_VALUE;
        for (int m = 0; m < 4; m++) { int d = (m & 2) != 0 ? -T[t][m & 1] : T[t][m & 1]; long dr = cl(r + d) - p[3*i], dg = cl(g + d) - p[3*i+1], db = cl(b + d) - p[3*i+2], q = 3*dr*dr + 6*dg*dg + db*db; if (q < be) { be = q; bm = m; } }
        e += be; s |= (long)(bm >> 1) << (16 + i) | (long)(bm & 1) << i; if (e >= best) break; }
      if (e < best) { best = e; bt = t; bs = s; } }
    return new long[]{best, bt, bs};
  }
  static final int[][][] IDS = new int[2][2][8];       // [flip][half]: pixel = x*4+y
  static { for (int f = 0; f < 2; f++) { int[] n = new int[2]; for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) { int h = f == 0 ? x / 2 : y / 2; IDS[f][h][n[h]++] = x*4+y; } } }
  static long block(int[] p) {
    long best = Long.MAX_VALUE, out = 0;
    for (int f = 0; f < 2; f++) { double[][] a = new double[2][3]; for (int h = 0; h < 2; h++) for (int i : IDS[f][h]) for (int c = 0; c < 3; c++) a[h][c] += p[3*i+c] / 8.0;
      for (int diff = 0; diff < 2; diff++) { int max = diff == 1 ? 31 : 15; int[][] q = new int[2][3]; long[][] r = new long[2][];
        for (int h = 0; h < 2; h++) { r[h] = new long[]{Long.MAX_VALUE, 0, 0};
          for (int s = -1; s <= 1; s++) { int[] k = new int[3]; boolean ok = true; for (int c = 0; c < 3; c++) { k[c] = Math.max(0, Math.min(max, (int)Math.round(a[h][c] * max / 255) + s)); if (diff == 1 && h == 1) { int d = k[c] - q[0][c]; if (d < -4 || d > 3) ok = false; } }
            if (!ok) continue; long[] z = diff == 1 ? half(p, IDS[f][h], x5(k[0]), x5(k[1]), x5(k[2])) : half(p, IDS[f][h], x4(k[0]), x4(k[1]), x4(k[2])); if (z[0] < r[h][0]) { r[h] = z; q[h] = k; } } }
        if (r[0][0] == Long.MAX_VALUE || r[1][0] == Long.MAX_VALUE || r[0][0] + r[1][0] >= best) continue;
        best = r[0][0] + r[1][0]; long w = 0;
        for (int c = 0; c < 3; c++) w |= (diff == 1 ? (long)q[0][c] << 3 | (q[1][c] - q[0][c] & 7) : (long)q[0][c] << 4 | q[1][c]) << (24 - 8*c);
        w |= r[0][1] << 5 | r[1][1] << 2 | diff << 1 | f; out = w << 32 | r[0][2] | r[1][2]; } }
    // planar: least squares plane per channel
    int[][] o = new int[3][3]; for (int c = 0; c < 3; c++) { double m = 0, sx = 0, sy = 0; for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) { int v = p[3*(x*4+y)+c]; m += v / 16.0; sx += v * (x - 1.5) / 20; sy += v * (y - 1.5) / 20; }
      int mx = c == 1 ? 127 : 63; double O = m - 1.5*sx - 1.5*sy; double[] v = {O, O + 4*sx, O + 4*sy}; for (int k = 0; k < 3; k++) o[c][k] = Math.max(0, Math.min(mx, (int)Math.round(v[k] * mx / 255))); }
    long e = 0; for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) for (int c = 0; c < 3; c++) { int O = c == 1 ? x7(o[c][0]) : x6(o[c][0]), H = c == 1 ? x7(o[c][1]) : x6(o[c][1]), V = c == 1 ? x7(o[c][2]) : x6(o[c][2]); long d = cl(x*(H-O) + y*(V-O) + 4*O + 2 >> 2) - p[3*(x*4+y)+c]; e += (c == 0 ? 3 : c == 1 ? 6 : 1) * d * d; }
    if (e < best) { long RO = o[0][0], GO = o[1][0], BO = o[2][0];
      long w = RO << 57 | (GO >> 6) << 56 | (GO & 63) << 49 | (BO >> 5) << 48 | (BO >> 3 & 3) << 43 | (BO & 7) << 39 | ((long)o[0][1] >> 1) << 34 | 1L << 33 | (o[0][1] & 1L) << 32 | (long)o[1][1] << 25 | (long)o[2][1] << 19 | (long)o[0][2] << 13 | (long)o[1][2] << 6 | o[2][2];
      if (over(w, 56)) w |= 1L << 63; if (over(w, 48)) w |= 1L << 55;
      for (int k = 0; k < 16; k++) { long z = w | (long)(k >> 1) << 45 | (long)(k & 1) << 42; if (over(z, 40)) { if (over(z, 56) || over(z, 48)) throw new RuntimeException("planar"); return z; } }
      throw new RuntimeException("planar B"); }
    return out;
  }
  static boolean over(long w, int s) { int b = (int)(w >> s + 3 & 31), d = (int)(w >> s & 7); if (d > 3) d -= 8; return b + d < 0 || b + d > 31; }
  public static void main(String[] a) throws Exception {
    long t0 = System.currentTimeMillis();
    TreeSet<String> sets = new TreeSet<>(); try (Stream<Path> l = Files.list(Path.of(a[0]))) { l.forEach(p -> sets.add(p.getFileName().toString().split("-")[0])); }
    for (String set : sets) {   // <design>_<texture>-<number>.jpg -> <design>/<texture>.etc
      List<Path> f; try (Stream<Path> s = Files.list(Path.of(a[0]))) { f = s.filter(p -> p.getFileName().toString().startsWith(set + "-")).sorted().toList(); }
      List<byte[]> r = f.parallelStream().map(p -> { try { BufferedImage im = ImageIO.read(p.toFile()); int w = im.getWidth(), h = im.getHeight(); int[] px = im.getRGB(0, 0, w, h, null, 0, w), q = new int[48]; java.nio.ByteBuffer o = java.nio.ByteBuffer.allocate(w * h / 2);
        for (int y = 0; y < h; y += 4) for (int x = 0; x < w; x += 4) { for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { int c = px[(y+j)*w+x+i], k = 3*(i*4+j); q[k] = c >> 16 & 255; q[k+1] = c >> 8 & 255; q[k+2] = c & 255; } o.putLong(block(q)); } return o.array(); } catch (IOException e) { throw new RuntimeException(e); } }).toList();
      try (OutputStream o = new FileOutputStream(a[1] + "/" + set.replace('_', '/') + ".etc")) { for (byte[] x : r) o.write(x); }
      System.out.println(set + " " + r.size() + " pictures, " + r.size() * (long)r.get(0).length / 1e6 + " MB, " + (System.currentTimeMillis() - t0) / 1000 + " s"); }
  }
}
