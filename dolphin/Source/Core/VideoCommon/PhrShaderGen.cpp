// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp renderer, step 1: material shaders in plain float math. See PhrShaderGen.h.
//
// Dolphin's body keeps every TEV value as an integer 0..255 (registers -1024..1023) and reproduces the hardware's
// fixed-point lerp, wrapping and rounding. Here a value is the same number divided by 255, and a stage is one
// multiply-add: d + bias +- mix(a, b, c), scaled and clamped. Exact integer behaviour is kept only where it decides
// what is drawn: the compare modes quantize their inputs, the a/b/c inputs wrap to 8 bits like the hardware when the
// register they read can be outside 0..1, and the result is rounded to Dolphin's integer form for the alpha test,
// fog and output, which stay Dolphin's code.

#include "VideoCommon/PhrShaderGen.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include "Common/IOFile.h"
#include "Common/StringUtil.h"

#include "Core/PrimeRecomp/AotCore.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/ConstantManager.h"
#include "VideoCommon/PixelShaderGen.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoConfig.h"

namespace PhrShaderGen
{
bool Enabled()
{
#ifdef ANDROID
  // PHR_MATERIALS: on by default on Android (played on the Thor since 2026-12-14, the shader lists are made with it); off on the
  // PC, where the test scripts choose it
  static const bool on = PrimeRecomp::Setting("PHR_MATERIALS", "1") == "1";
#else
  static const bool on = PrimeRecomp::Setting("PHR_MATERIALS") == "1";
#endif
  return on;
}

bool UniformLighting()
{
  static const bool on = PrimeRecomp::Setting("PHR_UNIFORM_LIGHT", "1") == "1";
  return on && !g_ActiveConfig.bEnablePixelLighting;
}

bool CleanTev()
{
  static const bool on = PrimeRecomp::Setting("PHR_CLEAN_TEV", "1") == "1";
  return on;
}

namespace
{
// Combiners that change nothing: prev = prev (d = prev, a = b = c = zero, add, no bias, scale 1, no clamp)
constexpr u32 KEEP_COLOR = 0xFFF0;
constexpr u32 KEEP_ALPHA = 0xFF80;
}  // namespace

void RemoveUnusedTev(pixel_shader_uid_data* uid, const BPMemory& bp)
{
  BlendingState blend;
  blend.Generate(bp);
  const bool blends_color = blend.blend_enable && blend.color_update;
  const bool color_out = blend.color_update || blend.logic_op_enable;
  // (from bp: uid->Pretest is a signed 2-bit field, so Pass, 2, reads back as -2 and never compares equal)
  const bool alpha_out =
      bp.alpha_test.TestResult() != AlphaTestResult::Pass || blend.logic_op_enable || (blend.alpha_update && !uid->useDstAlpha) ||
      (blends_color &&
       (blend.src_factor == SrcBlendFactor::SrcAlpha || blend.src_factor == SrcBlendFactor::InvSrcAlpha ||
        blend.dst_factor == DstBlendFactor::SrcAlpha || blend.dst_factor == DstBlendFactor::InvSrcAlpha));

  // Which registers (bit 0 prev, 1..3 c0..c2) are still read after the stage looked at
  const u32 last = uid->genMode_numtevstages;
  TevStageCombiner::ColorCombiner cc;
  TevStageCombiner::AlphaCombiner ac;
  cc.hex = uid->stagehash[last].cc;
  ac.hex = uid->stagehash[last].ac;
  u32 live_color = color_out ? 1u << static_cast<u32>(cc.dest.Value()) : 0;
  u32 live_alpha = alpha_out ? 1u << static_cast<u32>(ac.dest.Value()) : 0;

  for (u32 n = last + 1; n-- > 0;)
  {
    auto& stage = uid->stagehash[n];
    cc.hex = stage.cc;
    ac.hex = stage.ac;
    const u32 color_bit = 1u << static_cast<u32>(cc.dest.Value());
    const u32 alpha_bit = 1u << static_cast<u32>(ac.dest.Value());
    const bool alpha_used = (live_alpha & alpha_bit) != 0;
    const bool color_result_used = (live_color & color_bit) != 0;
    // These alpha compares take the stage's color inputs a and b: the color combiner then stays as it is
    const bool color_used = color_result_used || (alpha_used && ac.bias == TevBias::Compare &&
                                                  ac.compare_mode != TevCompareMode::A8);
    live_color &= ~color_bit;
    live_alpha &= ~alpha_bit;

    bool konst_color = false, konst_alpha = false, ras = false, tex = false;
    if (color_used)
    {
      for (const TevColorArg arg : {cc.a.Value(), cc.b.Value(), cc.c.Value(), cc.d.Value()})
      {
        const u32 v = static_cast<u32>(arg);
        if (v < 8)
          ((v & 1) != 0 ? live_alpha : live_color) |= 1u << (v / 2);
        konst_color |= arg == TevColorArg::Konst;
        ras |= arg == TevColorArg::RasColor || arg == TevColorArg::RasAlpha;
        tex |= arg == TevColorArg::TexColor || arg == TevColorArg::TexAlpha;
      }
    }
    else
    {
      stage.cc = KEEP_COLOR;
    }
    if (alpha_used)
    {
      for (const TevAlphaArg arg : {ac.a.Value(), ac.b.Value(), ac.c.Value(), ac.d.Value()})
      {
        const u32 v = static_cast<u32>(arg);
        if (v < 4)
          live_alpha |= 1u << v;
        konst_alpha |= arg == TevAlphaArg::Konst;
        ras |= arg == TevAlphaArg::RasAlpha;
        tex |= arg == TevAlphaArg::TexAlpha;
      }
    }
    else
    {
      stage.ac = KEEP_ALPHA;
    }

    if (!konst_color)
      stage.tevksel_kc = KonstSel{};
    if (!konst_alpha)
      stage.tevksel_ka = KonstSel{};
    if (!ras)
    {
      stage.tevorders_colorchan = RasColorChan{};
      stage.ras_swap_r = stage.ras_swap_g = stage.ras_swap_b = stage.ras_swap_a = ColorChannel{};
    }
    if (!tex)
      stage.tex_swap_r = stage.tex_swap_g = stage.tex_swap_b = stage.tex_swap_a = ColorChannel{};
  }
}

namespace
{
// A material's identity across runs: FNV-1a over its uid data (shown in PHR_MATLOG as h=)
u32 MaterialHash(const pixel_shader_uid_data* uid)
{
  const u8* p = reinterpret_cast<const u8*>(uid);
  u32 h = 2166136261u;
  for (u32 i = 0; i < uid->NumValues(); ++i)
    h = (h ^ p[i]) * 16777619u;
  return h;
}

// PHR_MATSKIP=h1,h2,...: those materials keep Dolphin's body (to find a wrong one by halving)
bool Skipped(const pixel_shader_uid_data* uid)
{
  static const std::vector<u32> skip = [] {
    std::vector<u32> v;
    for (const std::string& part : SplitString(PrimeRecomp::Setting("PHR_MATSKIP"), ','))
      if (!part.empty())
        v.push_back(static_cast<u32>(std::strtoul(part.c_str(), nullptr, 16)));
    return v;
  }();
  return !skip.empty() && std::find(skip.begin(), skip.end(), MaterialHash(uid)) != skip.end();
}

// Why a material is not covered (nullptr: covered)
const char* Unsupported(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid)
{
  if (!host_config.phr_float_materials)
    return "off";
  if (Skipped(uid))
    return "skipped";
  if (host_config.per_pixel_lighting || host_config.manual_texture_sampling || !host_config.backend_sampler_lod_bias)
    return "host config";
  // Not yet: z textures (need the last texture's integer value), bump alpha (rasterized alpha from an indirect
  // texture). Indirect texturing is covered: Dolphin's integer coordinate math, float colors.
  if (uid->ztex_op != ZTexOp::Disabled)
    return "z texture";
  const u32 stages = uid->genMode_numtevstages + 1;
  for (u32 n = 0; n < stages; ++n)
  {
    const auto& s = uid->stagehash[n];
    if (s.tevorders_colorchan == RasColorChan::AlphaBump ||
        s.tevorders_colorchan == RasColorChan::NormalizedAlphaBump)
      return "bump alpha";
  }
  return nullptr;
}
}  // namespace

bool Supports(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid)
{
  return Unsupported(host_config, uid) == nullptr;
}

void LogMaterial(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid)
{
  // PHR_MATLOG=<file>: one line per pixel shader generated: covered or why not, stages, texgens
  static const std::string path = PrimeRecomp::Setting("PHR_MATLOG");
  if (path.empty())
    return;
  static std::mutex mutex;
  static File::IOFile file(path, "w");
  const char* why = Unsupported(host_config, uid);
  std::lock_guard lock(mutex);
  // ...and when (seconds since the first line), to find the moment a material appears for a capture
  static const auto t0 = std::chrono::steady_clock::now();
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const std::string line = fmt::format("{} stages={} texgens={} ind={} t={:.1f} h={:08x}\n", why ? why : "float",
                                       uid->genMode_numtevstages + 1, uid->genMode_numtexgens,
                                       uid->genMode_numindstages, t, MaterialHash(uid));
  file.WriteString(line);
  file.Flush();
}

namespace
{
// Indirect texturing anywhere in the material: then all its stages use Dolphin's integer texture coordinates
bool UsesIndirect(const pixel_shader_uid_data* uid)
{
  if (uid->nIndirectStagesUsed != 0)
    return true;
  for (u32 n = 0; n <= uid->genMode_numtevstages; ++n)
  {
    if (uid->stagehash[n].tevind != 0)
      return true;
  }
  return false;
}

constexpr std::array<const char*, 4> kRegs{"prev", "c0", "c1", "c2"};
constexpr std::array<char, 4> kSwizzle{'r', 'g', 'b', 'a'};

// Which TEV register (0 prev .. 3 c2) a color/alpha argument reads, or -1
int ColorArgReg(TevColorArg a)
{
  const u32 v = static_cast<u32>(a);
  return v < 8 ? static_cast<int>(v / 2) : -1;
}
int AlphaArgReg(TevAlphaArg a)
{
  const u32 v = static_cast<u32>(a);
  return v < 4 ? static_cast<int>(v) : -1;
}
bool ColorArgReadsAlpha(TevColorArg a)
{
  const u32 v = static_cast<u32>(a);
  return v < 8 && (v & 1) != 0;
}

std::string ColorArg(TevColorArg a)
{
  static constexpr std::array<const char*, 16> table{
      "prev.rgb",    "prev.aaa",    "c0.rgb",      "c0.aaa",       "c1.rgb",
      "c1.aaa",      "c2.rgb",      "c2.aaa",      "textemp.rgb",  "textemp.aaa",
      "rastemp.rgb", "rastemp.aaa", "vec3(1.0)",   "vec3(128.0/255.0)", "konsttemp.rgb",
      "vec3(0.0)"};
  return table[static_cast<u32>(a)];
}
std::string AlphaArg(TevAlphaArg a)
{
  static constexpr std::array<const char*, 8> table{"prev.a",    "c0.a",      "c1.a",        "c2.a",
                                                    "textemp.a", "rastemp.a", "konsttemp.a", "0.0"};
  return table[static_cast<u32>(a)];
}

std::string KonstColor(KonstSel k)
{
  static constexpr std::array<int, 8> fixed{255, 223, 191, 159, 128, 96, 64, 32};
  const u32 v = static_cast<u32>(k);
  if (v < 8)
    return fmt::format("vec3({}.0/255.0)", fixed[v]);
  if (v < 0x0c)
    return "vec3(0.0)";
  if (v < 0x10)
    return fmt::format("vec3(" I_KCOLORS "[{}].rgb)/255.0", v - 0x0c);
  return fmt::format("vec3(float(" I_KCOLORS "[{}].{}))/255.0", (v - 0x10) % 4, "rgba"[(v - 0x10) / 4]);
}
std::string KonstAlpha(KonstSel k)
{
  static constexpr std::array<int, 8> fixed{255, 223, 191, 159, 128, 96, 64, 32};
  const u32 v = static_cast<u32>(k);
  if (v < 8)
    return fmt::format("{}.0/255.0", fixed[v]);
  if (v < 0x10)
    return "0.0";
  return fmt::format("float(" I_KCOLORS "[{}].{})/255.0", (v - 0x10) % 4, "rgba"[(v - 0x10) / 4]);
}

struct Range
{
  // Whether each register's rgb / alpha is known to be within 0..1 (then reading it as an a/b/c input needs no
  // 8-bit wrap). Registers start from the game's register values: unknown.
  std::array<bool, 4> rgb{};
  std::array<bool, 4> a{};
};

std::string WrappedColor(TevColorArg arg, const Range& r)
{
  const int reg = ColorArgReg(arg);
  if (reg < 0)
    return ColorArg(arg);
  const bool in_range = ColorArgReadsAlpha(arg) ? r.a[reg] : r.rgb[reg];
  return in_range ? ColorArg(arg) : "phr_wrap8(" + ColorArg(arg) + ")";
}
std::string WrappedAlpha(TevAlphaArg arg, const Range& r)
{
  const int reg = AlphaArgReg(arg);
  if (reg < 0 || r.a[reg])
    return AlphaArg(arg);
  return "phr_wrap8(" + AlphaArg(arg) + ")";
}

const char* BiasTerm(TevBias b)
{
  switch (b)
  {
  case TevBias::AddHalf:
    return " + 128.0/255.0";
  case TevBias::SubHalf:
    return " - 128.0/255.0";
  default:
    return "";
  }
}
const char* ScaleFactor(TevScale s)
{
  switch (s)
  {
  case TevScale::Scale2:
    return " * 2.0";
  case TevScale::Scale4:
    return " * 4.0";
  case TevScale::Divide2:
    return " * 0.5";
  default:
    return "";
  }
}

// A regular stage: (d + bias +- lerp(a, b, c)) * scale. Divide2 rounds down like the hardware's shift (511 -> 255):
// the float half 255.5 would otherwise round to 256 and wrap to 0 where the register is unclamped or the final
// output (+0.01 absorbs float error in the lerp).
std::string Regular(const char* d, const char* lerp, TevBias bias, TevOp op, TevScale scale)
{
  const std::string sum = fmt::format("({}{} {} {})", d, BiasTerm(bias), op == TevOp::Sub ? '-' : '+', lerp);
  if (scale == TevScale::Divide2)
    return fmt::format("(floor({} * 127.5 + 0.01) / 255.0)", sum);
  return sum + ScaleFactor(scale);
}

// Compare modes work on the hardware's 8-bit values, so quantize their inputs
std::string ColorCompare(TevCompareMode mode, TevComparison cmp)
{
  const bool eq = cmp == TevComparison::EQ;
  const char* op = eq ? "==" : ">";
  switch (mode)
  {
  case TevCompareMode::R8:
    return fmt::format("((round(tevin_a.r*255.0) {} round(tevin_b.r*255.0)) ? tevin_c.rgb : vec3(0.0))", op);
  case TevCompareMode::GR16:
    return fmt::format("((dot(round(tevin_a.rgb*255.0), vec3(1.0,256.0,0.0)) {} "
                       "dot(round(tevin_b.rgb*255.0), vec3(1.0,256.0,0.0))) ? tevin_c.rgb : vec3(0.0))",
                       op);
  case TevCompareMode::BGR24:
    return fmt::format("((dot(round(tevin_a.rgb*255.0), vec3(1.0,256.0,65536.0)) {} "
                       "dot(round(tevin_b.rgb*255.0), vec3(1.0,256.0,65536.0))) ? tevin_c.rgb : vec3(0.0))",
                       op);
  default:  // RGB8: per component
    return fmt::format("(vec3({}(round(tevin_a.rgb*255.0), round(tevin_b.rgb*255.0))) * tevin_c.rgb)",
                       eq ? "equal" : "greaterThan");
  }
}
std::string AlphaCompare(TevCompareMode mode, TevComparison cmp)
{
  const char* op = cmp == TevComparison::EQ ? "==" : ">";
  switch (mode)
  {
  case TevCompareMode::R8:
    return fmt::format("((round(tevin_a.r*255.0) {} round(tevin_b.r*255.0)) ? tevin_c.a : 0.0)", op);
  case TevCompareMode::GR16:
    return fmt::format("((dot(round(tevin_a.rgb*255.0), vec3(1.0,256.0,0.0)) {} "
                       "dot(round(tevin_b.rgb*255.0), vec3(1.0,256.0,0.0))) ? tevin_c.a : 0.0)",
                       op);
  case TevCompareMode::BGR24:
    return fmt::format("((dot(round(tevin_a.rgb*255.0), vec3(1.0,256.0,65536.0)) {} "
                       "dot(round(tevin_b.rgb*255.0), vec3(1.0,256.0,65536.0))) ? tevin_c.a : 0.0)",
                       op);
  default:  // A8
    return fmt::format("((round(tevin_a.a*255.0) {} round(tevin_b.a*255.0)) ? tevin_c.a : 0.0)", op);
  }
}

void WriteStage(ShaderCode& out, const pixel_shader_uid_data* uid, u32 n, Range& range)
{
  const auto& stage = uid->stagehash[n];
  TevStageCombiner::ColorCombiner cc;
  TevStageCombiner::AlphaCombiner ac;
  cc.hex = stage.cc;
  ac.hex = stage.ac;
  out.Write("\n\t// TEV stage {}\n", n);

  // Same quirk as Dolphin: a texcoord beyond the number of texgens reads texcoord 0
  u32 texcoord = stage.tevorders_texcoord;
  if (texcoord >= uid->genMode_numtexgens)
    texcoord = 0;

  const auto uses_color = [&](TevColorArg x) { return cc.a == x || cc.b == x || cc.c == x || cc.d == x; };
  const auto uses_alpha = [&](TevAlphaArg x) { return ac.a == x || ac.b == x || ac.c == x || ac.d == x; };

  if (uses_color(TevColorArg::RasColor) || uses_color(TevColorArg::RasAlpha) || uses_alpha(TevAlphaArg::RasAlpha))
  {
    const char* src = stage.tevorders_colorchan == RasColorChan::Color0 ? "col0" :
                      stage.tevorders_colorchan == RasColorChan::Color1 ? "col1" :
                                                                           "vec4(0.0)";
    out.Write("\trastemp = {}.{}{}{}{};\n", src, kSwizzle[u32(stage.ras_swap_r)], kSwizzle[u32(stage.ras_swap_g)],
              kSwizzle[u32(stage.ras_swap_b)], kSwizzle[u32(stage.ras_swap_a)]);
  }

  const bool indirect = UsesIndirect(uid);
  if (indirect)
    PhrWriteIndirectOp(out, uid, static_cast<int>(n), texcoord);

  if (stage.tevorders_enable && uid->genMode_numtexgens > 0 && indirect)
  {
    // Dolphin's fixed-point coordinate (1/128 texel), as its sampleTexture divides it
    out.Write("\ttextemp = texture(samp[{0}], vec3(vec2(tevcoord.xy) / vec2(" I_TEXDIMS "[{0}].xy * 128), "
              "float(layer))).{1}{2}{3}{4};\n",
              stage.tevorders_texmap, kSwizzle[u32(stage.tex_swap_r)], kSwizzle[u32(stage.tex_swap_g)],
              kSwizzle[u32(stage.tex_swap_b)], kSwizzle[u32(stage.tex_swap_a)]);
  }
  else if (stage.tevorders_enable && uid->genMode_numtexgens > 0)
  {
    out.Write("\ttextemp = texture(samp[{0}], vec3(uv{1} / vec2(" I_TEXDIMS "[{0}].xy), float(layer))).{2}{3}{4}{5};\n",
              stage.tevorders_texmap, texcoord, kSwizzle[u32(stage.tex_swap_r)], kSwizzle[u32(stage.tex_swap_g)],
              kSwizzle[u32(stage.tex_swap_b)], kSwizzle[u32(stage.tex_swap_a)]);
  }
  else if (uid->genMode_numtexgens == 0)
  {
    out.Write("\ttextemp = vec4(0.0);\n");
  }
  else
  {
    out.Write("\ttextemp = vec4(1.0);\n");
  }

  if (uses_color(TevColorArg::Konst) || uses_alpha(TevAlphaArg::Konst))
    out.Write("\tkonsttemp = vec4({}, {});\n", KonstColor(stage.tevksel_kc), KonstAlpha(stage.tevksel_ka));

  out.Write("\ttevin_a = vec4({}, {});\n", WrappedColor(cc.a, range), WrappedAlpha(ac.a, range));
  out.Write("\ttevin_b = vec4({}, {});\n", WrappedColor(cc.b, range), WrappedAlpha(ac.b, range));
  out.Write("\ttevin_c = vec4({}, {});\n", WrappedColor(cc.c, range), WrappedAlpha(ac.c, range));
  out.Write("\ttevin_d = vec4({}, {});\n", ColorArg(cc.d), AlphaArg(ac.d));

  // "prev = prev" (RemoveUnusedTev): nothing to write, and what is known about the register's range stays
  const bool keep_color = cc.hex == KEEP_COLOR;
  const bool keep_alpha = ac.hex == KEEP_ALPHA;

  const char* lo3 = cc.clamp ? "vec3(0.0)" : "vec3(-1024.0/255.0)";
  const char* hi3 = cc.clamp ? "vec3(1.0)" : "vec3(1023.0/255.0)";
  if (keep_color)
  {
  }
  else if (cc.bias != TevBias::Compare)
  {
    out.Write("\t{}.rgb = clamp({}, {}, {});\n", kRegs[u32(cc.dest.Value())],
              Regular("tevin_d.rgb", "mix(tevin_a.rgb, tevin_b.rgb, tevin_c.rgb)", cc.bias, cc.op, cc.scale), lo3,
              hi3);
  }
  else
  {
    out.Write("\t{}.rgb = clamp(tevin_d.rgb + {}, {}, {});\n", kRegs[u32(cc.dest.Value())],
              ColorCompare(cc.compare_mode, cc.comparison), lo3, hi3);
  }

  const char* lo1 = ac.clamp ? "0.0" : "-1024.0/255.0";
  const char* hi1 = ac.clamp ? "1.0" : "1023.0/255.0";
  if (keep_alpha)
  {
  }
  else if (ac.bias != TevBias::Compare)
  {
    out.Write("\t{}.a = clamp({}, {}, {});\n", kRegs[u32(ac.dest.Value())],
              Regular("tevin_d.a", "mix(tevin_a.a, tevin_b.a, tevin_c.a)", ac.bias, ac.op, ac.scale), lo1, hi1);
  }
  else
  {
    out.Write("\t{}.a = clamp(tevin_d.a + {}, {}, {});\n", kRegs[u32(ac.dest.Value())],
              AlphaCompare(ac.compare_mode, ac.comparison), lo1, hi1);
  }

  if (!keep_color)
    range.rgb[u32(cc.dest.Value())] = cc.clamp;
  if (!keep_alpha)
    range.a[u32(ac.dest.Value())] = ac.clamp;
}
}  // namespace

void WriteFragmentBody(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid, ShaderCode& out)
{
  const u32 stages = uid->genMode_numtevstages + 1;
  out.Write("\t// Prime Recomp float TEV ({} stages)\n", stages);
  out.Write("\tvec4 col0 = frag_input.color_0;\n"
            "\tvec4 col1 = frag_input.color_1;\n"
            "\tint layer = frag_input.layer;\n");
  out.Write("\tvec4 prev = vec4(" I_COLORS "[0]) / 255.0, c0 = vec4(" I_COLORS "[1]) / 255.0,"
            " c1 = vec4(" I_COLORS "[2]) / 255.0, c2 = vec4(" I_COLORS "[3]) / 255.0;\n"
            "\tvec4 rastemp = vec4(0.0), textemp = vec4(0.0), konsttemp = vec4(0.0);\n"
            "\tvec4 tevin_a, tevin_b, tevin_c, tevin_d;\n");
  for (u32 i = 0; i < uid->genMode_numtexgens; ++i)
  {
    out.Write("\tvec2 uv{0} = (frag_input.tex{0}.z == 0.0 ? frag_input.tex{0}.xy : frag_input.tex{0}.xy / "
              "frag_input.tex{0}.z) * vec2(" I_TEXDIMS "[{0}].zw);\n",
              i);
  }

  if (UsesIndirect(uid))
  {
    out.Write("\tint alphabump = 0;\n"
              "\tint3 tevcoord = int3(0, 0, 0);\n"
              "\tint2 wrappedcoord = int2(0, 0), tempcoord = int2(0, 0);\n");
    PhrWriteIndirectLookups(out, uid);
  }

  Range range;
  for (u32 n = 0; n < stages; ++n)
    WriteStage(out, uid, n, range);

  // The last stage's result is the output whichever register it wrote
  TevStageCombiner::ColorCombiner last_cc;
  TevStageCombiner::AlphaCombiner last_ac;
  last_cc.hex = uid->stagehash[uid->genMode_numtevstages].cc;
  last_ac.hex = uid->stagehash[uid->genMode_numtevstages].ac;
  if (last_cc.dest != TevOutput::Prev)
    out.Write("\tprev.rgb = {}.rgb;\n", kRegs[u32(last_cc.dest.Value())]);
  if (last_ac.dest != TevOutput::Prev)
    out.Write("\tprev.a = {}.a;\n", kRegs[u32(last_ac.dest.Value())]);

  out.Write("\tfrag_output.last_texture = ivec4(0);\n"
            "\tfrag_output.main = ivec4(floor(prev * 255.0 + 0.5));\n");
}
}  // namespace PhrShaderGen
