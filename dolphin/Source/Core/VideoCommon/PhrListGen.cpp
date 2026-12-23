// Copyright 2026 Prime Recomp
// SPDX-License-Identifier: GPL-2.0-or-later

#include "VideoCommon/PhrListGen.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

#include <fmt/format.h>

#ifdef ANDROID
#include <android/log.h>
#endif

#include "Common/CommonPaths.h"
#include "Common/FileUtil.h"
#include "Common/Swap.h"
#include "Core/PrimeRecomp/AotCore.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/BoundingBox.h"
#include "VideoCommon/GXPipelineTypes.h"
#include "VideoCommon/PhrShaderGen.h"
#include "VideoCommon/PixelShaderGen.h"
#include "VideoCommon/GeometryShaderGen.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/RenderState.h"
#include "VideoCommon/ShaderCache.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoConfig.h"
#include "VideoCommon/VertexLoaderManager.h"
#include "VideoCommon/VertexManagerBase.h"
#include "VideoCommon/VertexShaderGen.h"
#include "VideoCommon/XFMemory.h"

namespace PhrListGen
{
u64 ConfigFingerprint()
{
  const ShaderHostConfig host = g_shader_cache ? g_shader_cache->GetHostConfig() : ShaderHostConfig::GetCurrent();
  return u64{host.bits} | u64{g_ActiveConfig.bForceTrueColor} << 32 | u64{g_ActiveConfig.bBBoxEnable} << 33 |
         u64{PhrShaderGen::CleanTev()} << 34 |
         u64{VideoCommon::GX_PIPELINE_UID_VERSION} << 40;
}

namespace
{
u32 BE32(const u8* p)
{
  return Common::swap32(p);
}
u16 BE16(const u8* p)
{
  return Common::swap16(p);
}

// Retro's TEV stage (inputs 4 x 5 bits a,b,c,d; combiner op 0-3, bias 4-5, scale 6-7, clamp 8, dest 9-10) -> BP combiner.
// Compare ops (op > 1) carry the comparison in bias 3, the op bit and the scale field, as GX does.
u32 Combiner(u32 inputs, u32 comb, bool alpha)
{
  const u32 a = inputs & 31, b = inputs >> 5 & 31, c = inputs >> 10 & 31, d = inputs >> 15 & 31;
  u32 op = comb & 15, bias = comb >> 4 & 3, scale = comb >> 6 & 3;
  const u32 clamp = comb >> 8 & 1, dest = comb >> 9 & 3;
  if (op > 1)
  {
    bias = 3;
    scale = op >> 1 & 3;
    op &= 1;
  }
  const u32 high = bias << 16 | op << 18 | clamp << 19 | scale << 20 | dest << 22;
  if (alpha)
    return (d & 7) << 4 | (c & 7) << 7 | (b & 7) << 10 | (a & 7) << 13 | high;
  return (d & 15) | (c & 15) << 4 | (b & 15) << 8 | (a & 15) << 12 | high;
}

// GX_ChannelID (Retro's stage byte) -> tevorder RasColorChan.
u8 RasChan(u8 id)
{
  switch (id)
  {
  case 0: case 2: case 4: return 0;  // COLOR0, ALPHA0, COLOR0A0
  case 1: case 3: case 5: return 1;  // COLOR1, ALPHA1, COLOR1A1
  case 7: return 5;                  // ALPHA_BUMP
  case 8: return 6;                  // ALPHA_BUMPN
  default: return 7;                 // COLOR_ZERO / NULL
  }
}

// Retro's texgen word: type 0-3 (GXTexGenType), source 4-8 (GXTexGenSrc), matrix 9-13, normalize 14, post matrix 15-20.
TexGen MakeTexGen(u32 w)
{
  TexGen t;
  const u32 type = w & 15, src = w >> 4 & 31;
  t.normalize = (w >> 14 & 1) != 0;
  t.post = static_cast<u8>(w >> 15 & 63);
  t.stq = type == 0;  // GX_TG_MTX3x4 (MTX2x4 = 1: ST)
  t.type = 0;         // regular
  if (type > 1)
    t.supported = false;  // bump / SRTG: not seen in Prime 1's materials yet
  if (src <= 3)
  {
    t.abc1 = true;
    t.row = src == 0 ? 0 : src == 1 ? 1 : static_cast<u8>(src + 1);  // POS, NRM, BINRM 3, TANGENT 4
  }
  else if (src <= 11)
  {
    t.row = static_cast<u8>(src + 1);  // TEX0..7 -> rows 5..12
  }
  else
  {
    t.supported = false;
  }
  return t;
}

// A captured GX state with the material it was drawn with: stages [n, drawn) and texgens [gens, drawn_gens) are the
// engine's own (appended after the material).
struct Template
{
  std::unique_ptr<u8[]> bp, xf;
  u32 mark = 0, n = 0, drawn = 0, gens = 0, drawn_gens = 0;
};
struct Check
{
  FILE* f = nullptr;
  std::mutex mutex;
  std::map<u32, std::string> calls;
  std::set<std::string> seen;
  std::map<std::string, Template> templates;
};

// One TEV stage's registers (combiners, its half of the order and konst-select registers).
struct StageRegs
{
  u32 cc, ac, texmap, texcoord, enable, colorchan, kc, ka, ind;
};
StageRegs GetStage(const BPMemory& bp, u32 i)
{
  const TwoTevStageOrders& o = bp.tevorders[i / 2];
  const TevKSel& k = bp.tevksel.ksel[i / 2];
  const bool odd = i & 1;
  return {bp.combiners[i].colorC.hex,
          bp.combiners[i].alphaC.hex,
          o.getTexMap(odd),
          o.getTexCoord(odd),
          o.getEnable(odd),
          static_cast<u32>(o.getColorChan(odd)),
          static_cast<u32>(odd ? k.kcsel_odd.Value() : k.kcsel_even.Value()),
          static_cast<u32>(odd ? k.kasel_odd.Value() : k.kasel_even.Value()),
          bp.tevind[i].hex};
}
void SetStage(BPMemory& bp, u32 i, const StageRegs& r)
{
  bp.tevind[i].hex = r.ind;
  bp.combiners[i].colorC.hex = r.cc;
  bp.combiners[i].alphaC.hex = r.ac;
  TwoTevStageOrders& o = bp.tevorders[i / 2];
  TevKSel& k = bp.tevksel.ksel[i / 2];
  if (i & 1)
  {
    o.texmap_odd = r.texmap;
    o.texcoord_odd = r.texcoord;
    o.enable_tex_odd = r.enable != 0;
    o.colorchan_odd = static_cast<RasColorChan>(r.colorchan);
    k.kcsel_odd = static_cast<KonstSel>(r.kc);
    k.kasel_odd = static_cast<KonstSel>(r.ka);
  }
  else
  {
    o.texmap_even = r.texmap;
    o.texcoord_even = r.texcoord;
    o.enable_tex_even = r.enable != 0;
    o.colorchan_even = static_cast<RasColorChan>(r.colorchan);
    k.kcsel_even = static_cast<KonstSel>(r.kc);
    k.kasel_even = static_cast<KonstSel>(r.ka);
  }
}
Check& Ck()
{
  static Check* const c = [] {
    auto* x = new Check;
    const std::string path = PrimeRecomp::Setting("PHR_LISTGEN_CHECK", "");
    if (!path.empty())
      x->f = std::fopen(path.c_str(), "w");
    return x;
  }();
  return *c;
}

// Hex text -> bytes; empty on an odd length or a non-hex character (a trailing CR is ignored).
std::vector<u8> Unhex(std::string_view s)
{
  if (!s.empty() && s.back() == '\r')
    s.remove_suffix(1);
  std::vector<u8> out;
  if (s.size() % 2)
    return out;
  auto nib = [](char ch) {
    if (ch >= '0' && ch <= '9')
      return ch - '0';
    ch |= 0x20;
    return ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
  };
  out.reserve(s.size() / 2);
  for (size_t i = 0; i < s.size(); i += 2)
  {
    const int hi = nib(s[i]), lo = nib(s[i + 1]);
    if (hi < 0 || lo < 0)
      return {};
    out.push_back(static_cast<u8>(hi << 4 | lo));
  }
  return out;
}

std::string StageText(const pixel_shader_uid_data& p, u32 i)
{
  const auto& s = p.stagehash[i];
  return fmt::format("{:06x},{:06x},{},{},{},{},{},{}", u32{s.cc}, u32{s.ac}, u32{s.tevorders_texcoord},
                     u32{s.tevorders_enable}, u32{s.tevorders_texmap}, static_cast<u32>(s.tevorders_colorchan),
                     static_cast<u32>(s.tevksel_kc), static_cast<u32>(s.tevksel_ka));
}
}  // namespace

bool ParseMaterial(const u8* d, size_t size, Material* out, int game)
{
  size_t p = 0;
  auto need = [&](size_t n) { return p + n <= size; };
  if (!need(8))
    return false;
  out->flags = BE32(d);
  const u32 ntex = BE32(d + 4);
  p = 8;
  const size_t head = game == 2 ? 16 : 8;  // vertex attribute flags, (Prime 2: 0, a set of bits,) group
  if (ntex > 16 || !need(4 * ntex + head))
    return false;
  p += 4 * ntex;
  out->vtx = BE32(d + p);
  p += head;
  if (out->flags & 8)
  {
    if (!need(4))
      return false;
    const u32 nk = BE32(d + p);
    if (nk > 4)
      return false;
    p += 4 + 4 * nk;
  }
  if (!need(4))
    return false;
  out->blend_dst = BE16(d + p);
  out->blend_src = BE16(d + p + 2);
  p += 4;
  if (out->flags & 0x400)
    p += 4;
  if (!need(4))
    return false;
  out->color_channels = BE32(d + p);
  if (out->color_channels > 4)
    return false;
  p += 4 + 4 * out->color_channels;
  if (!need(4))
    return false;
  const u32 ntev = BE32(d + p);
  p += 4;
  if (ntev == 0 || ntev > 16 || !need(24 * ntev + 4))
    return false;
  const u8* st = d + p;
  const u8* in = d + p + 20 * ntev;
  out->stages.clear();
  for (u32 i = 0; i < ntev; i++)
  {
    const u8* s = st + 20 * i;
    const u8* t = in + 4 * i;
    Stage g;
    g.cc = Combiner(BE32(s), BE32(s + 8), false);
    g.ac = Combiner(BE32(s + 4), BE32(s + 12), true);
    g.kasel = s[17];
    g.kcsel = s[18];
    g.colorchan = RasChan(s[19]);
    g.enable = t[2] != 0xFF;
    g.texmap = g.enable ? (t[2] & 7) : 0;
    g.texcoord = t[3] != 0xFF ? (t[3] & 7) : 0;
    out->stages.push_back(g);
  }
  p += 24 * ntev;
  const u32 ngen = BE32(d + p);
  p += 4;
  if (ngen > 8 || !need(4 * ngen))
    return false;
  out->texgens.clear();
  for (u32 i = 0; i < ngen; i++)
    out->texgens.push_back(MakeTexGen(BE32(d + p + 4 * i)));
  return true;
}

void Apply(const Material& m, BPMemory& bp, XFMemory& xf)
{
  if (m.stages.size() > 16 || m.texgens.size() > 8)
    return;
  for (u32 i = 0; i < m.stages.size(); i++)
  {
    const Stage& s = m.stages[i];
    // Prime 1 materials are direct (the indirect ones, flag 0x400, are matched only to 0x400 templates and keep the
    // template's setup); never leave a template's indirect stage under a direct material stage.
    if (!(m.flags & 0x400))
      bp.tevind[i].hex = 0;
    bp.combiners[i].colorC.hex = s.cc;
    bp.combiners[i].alphaC.hex = s.ac;  // swaps 0
    TwoTevStageOrders& o = bp.tevorders[i / 2];
    TevKSel& k = bp.tevksel.ksel[i / 2];
    if (i & 1)
    {
      o.texmap_odd = s.texmap;
      o.texcoord_odd = s.texcoord;
      o.enable_tex_odd = s.enable;
      o.colorchan_odd = static_cast<RasColorChan>(s.colorchan);
      k.kcsel_odd = static_cast<KonstSel>(s.kcsel);
      k.kasel_odd = static_cast<KonstSel>(s.kasel);
    }
    else
    {
      o.texmap_even = s.texmap;
      o.texcoord_even = s.texcoord;
      o.enable_tex_even = s.enable;
      o.colorchan_even = static_cast<RasColorChan>(s.colorchan);
      k.kcsel_even = static_cast<KonstSel>(s.kcsel);
      k.kasel_even = static_cast<KonstSel>(s.kasel);
    }
  }
  for (u32 i = 0; i < m.texgens.size(); i++)
  {
    const TexGen& t = m.texgens[i];
    TexMtxInfo& info = xf.texMtxInfo[i];
    info.projection = t.stq ? TexSize::STQ : TexSize::ST;
    info.inputform = t.abc1 ? TexInputForm::ABC1 : TexInputForm::AB11;
    info.texgentype = static_cast<TexGenType>(t.type);
    info.sourcerow = static_cast<SourceRow>(t.row);
    xf.postMtxInfo[i].index = t.post;
    xf.postMtxInfo[i].normalize = t.normalize;
  }
}

namespace
{
std::string Hex(const void* p, size_t n)
{
  std::string out;
  out.reserve(2 * n);
  const u8* b = static_cast<const u8*>(p);
  for (size_t i = 0; i < n; i++)
    out += fmt::format("{:02x}", b[i]);
  return out;
}

// Saves bpmem / xfmem / the vertex components and puts them back on scope exit (the UID functions read the globals;
// callers run with no draw in flight).
class StateSwap
{
public:
  StateSwap()
      : m_bp(std::make_unique<u8[]>(sizeof(BPMemory))), m_xf(std::make_unique<u8[]>(sizeof(XFMemory))),
        m_components(VertexLoaderManager::g_current_components)
  {
    std::memcpy(m_bp.get(), &bpmem, sizeof(BPMemory));
    std::memcpy(m_xf.get(), &xfmem, sizeof(XFMemory));
  }
  ~StateSwap()
  {
    std::memcpy(&bpmem, m_bp.get(), sizeof(BPMemory));
    std::memcpy(&xfmem, m_xf.get(), sizeof(XFMemory));
    VertexLoaderManager::g_current_components = m_components;
  }
  StateSwap(const StateSwap&) = delete;
  StateSwap& operator=(const StateSwap&) = delete;

private:
  std::unique_ptr<u8[]> m_bp, m_xf;
  u32 m_components;
};

// Template counts: stages [n, drawn) and texgens [gens, drawn_gens) are the engine's own.
struct TemplateCounts
{
  u32 n = 0, drawn = 0, gens = 0, drawn_gens = 0;
  bool Valid() const { return n <= drawn && drawn <= 16 && gens <= drawn_gens && drawn_gens <= 8; }
  bool Fits(const Material& m) const
  {
    return m.stages.size() <= 16 && m.texgens.size() <= 8 && m.stages.size() + (drawn - n) <= 16 &&
           m.texgens.size() + (drawn_gens - gens) <= 8;
  }
};

// The material over the template state, the template's engine stages and texgens moved to follow it. False (state
// untouched) if the counts do not fit.
bool ApplyTemplate(const Material& m, const BPMemory& tbp, const XFMemory& txf, const TemplateCounts& c)
{
  if (!c.Valid() || !c.Fits(m))
    return false;
  const u32 n = static_cast<u32>(m.stages.size()), gens = static_cast<u32>(m.texgens.size());
  const u32 tail = c.drawn - c.n, tail_gens = c.drawn_gens - c.gens;
  std::memcpy(&bpmem, &tbp, sizeof(BPMemory));
  std::memcpy(&xfmem, &txf, sizeof(XFMemory));
  Apply(m, bpmem, xfmem);
  for (u32 j = 0; j < tail; j++)
    SetStage(bpmem, n + j, GetStage(tbp, c.n + j));
  bpmem.genMode.numtevstages = n + tail - 1;
  for (u32 j = 0; j < tail_gens; j++)
  {
    xfmem.texMtxInfo[gens + j].hex = txf.texMtxInfo[c.gens + j].hex;
    xfmem.postMtxInfo[gens + j].hex = txf.postMtxInfo[c.gens + j].hex;
  }
  xfmem.numTexGen.numTexGens = gens + tail_gens;
  bpmem.genMode.numtexgens = gens + tail_gens;
  return true;
}

constexpr size_t XF_REGISTERS_SIZE = sizeof(XFMemory) - 4 * 0x1000;

// The primitive type as this backend draws it: strips only with primitive restart (VertexManagerBase primitive_from_gx);
// the files may come from a machine with another answer.
PrimitiveType DrawnPrimitive(u32 prim)
{
  const auto p = static_cast<PrimitiveType>(prim);
  if (p != PrimitiveType::Triangles && p != PrimitiveType::TriangleStrip)
    return p;
  return g_backend_info.bSupportsPrimitiveRestart ? PrimitiveType::TriangleStrip : PrimitiveType::Triangles;
}

// The pipeline drawn under the global GX state with this vertex format.
VideoCommon::SerializedGXPipelineUid PipelineOfState(const PortableVertexDeclaration& decl, PrimitiveType prim)
{
  VideoCommon::SerializedGXPipelineUid u;
  std::memset(static_cast<void*>(&u), 0, sizeof(u));
  u.vertex_decl = decl;
  u.vs_uid = GetVertexShaderUid();
  u.gs_uid = GetGeometryShaderUid(prim);
  u.ps_uid = GetPixelShaderUid();
  RasterizationState rs = {};
  rs.Generate(bpmem, prim);
  DepthState ds = {};
  ds.Generate(bpmem);
  BlendingState bs = {};
  bs.Generate(bpmem);
  u.rasterization_state_bits = rs.hex;
  u.depth_state_bits = ds.hex;
  u.blending_state_bits = bs.hex;
  return u;
}

// A drawn pipeline as the GX state it was drawn under: portable, unlike a serialized UID (bit fields, which MSVC and
// clang lay out differently, under one machine's video config). Text: "PRIM COMPONENTS DECLHEX BPHEX XFHEX", XF being
// its registers (from word 0x1000) and BP the registers a UID reads (the others zero).
struct DrawState
{
  u32 prim = 0, components = 0;
  PortableVertexDeclaration decl{};
  std::vector<u8> bp, xf;  // sizeof(BPMemory), XF_REGISTERS_SIZE
};

// A UID that reads another register needs it here, and a new template format number (TemplateHeader): old files have 0 there.
bool BpRegisterMatters(size_t reg)
{
  return reg == 0x00 || (reg >= 0x10 && reg < 0x20) || (reg >= 0x27 && reg < 0x30) || (reg >= 0x40 && reg < 0x44) ||
         (reg >= 0xC0 && reg < 0xE0) || reg == 0xE8 /* fog range */ || (reg >= 0xEE && reg < 0xFE);
}

// all_bp: the registers no UID reads too (to look into a state that does not give its pipeline back).
DrawState CurrentDrawState(const PortableVertexDeclaration& decl, bool all_bp = false)
{
  DrawState d;
  d.prim = static_cast<u32>(g_vertex_manager->GetCurrentPrimitiveType());
  d.components = VertexLoaderManager::g_current_components;
  d.decl = decl;
  const u8* bp = reinterpret_cast<const u8*>(&bpmem);
  d.bp.assign(bp, bp + sizeof(BPMemory));
  for (size_t reg = 0; reg < sizeof(BPMemory) / 4; reg++)
  {
    if (!all_bp && !BpRegisterMatters(reg))
      std::memset(&d.bp[4 * reg], 0, 4);
  }
  const u8* xf = reinterpret_cast<const u8*>(&xfmem);
  d.xf.assign(xf + 4 * 0x1000, xf + sizeof(XFMemory));
  return d;
}

std::string Text(const DrawState& d)
{
  return fmt::format("{} {:x} {} {} {}", d.prim, d.components, Hex(&d.decl, sizeof(d.decl)), Hex(d.bp.data(), d.bp.size()),
                     Hex(d.xf.data(), d.xf.size()));
}

// What a template file's numbers must keep to: they index tables in the UID functions and the backends (review
// 2026-12-15, finding 1; a damaged file must not read out of bounds).
bool ValidDecl(const PortableVertexDeclaration& d)
{
  if (d.stride <= 0 || d.stride > 256 || d.stride % 4 != 0 || !d.position.enable)
    return false;
  const auto valid = [&d](const AttributeFormat& a) {
    return !a.enable || (a.type >= ComponentFormat::UByte && a.type <= ComponentFormat::Float && a.components >= 1 &&
                         a.components <= 4 && a.offset >= 0 && a.offset < d.stride);
  };
  return valid(d.position) && std::all_of(d.normals.begin(), d.normals.end(), valid) &&
         std::all_of(d.colors.begin(), d.colors.end(), valid) &&
         std::all_of(d.texcoords.begin(), d.texcoords.end(), valid) && valid(d.posmtx);
}

// bp: sizeof(BPMemory) bytes; xf_registers: XF_REGISTERS_SIZE bytes.
bool ValidRegisters(const u8* bp, const u8* xf_registers)
{
  GenMode mode;
  std::memcpy(static_cast<void*>(&mode), bp, sizeof(mode));  // register 0
  const auto xf_word = [xf_registers](size_t offset) {  // offset: of a member of XFMemory
    u32 v;
    std::memcpy(&v, xf_registers + offset - 4 * 0x1000, sizeof(v));
    return v;
  };
  NumTexGen gens;
  gens.hex = xf_word(offsetof(XFMemory, numTexGen));
  NumColorChannel channels;
  channels.hex = xf_word(offsetof(XFMemory, numChan));
  if (gens.numTexGens > 8 || gens.numTexGens != mode.numtexgens || channels.numColorChans > 2 ||
      channels.numColorChans != mode.numcolchans || mode.numindstages > 4)
    return false;
  for (u32 i = 0; i < gens.numTexGens; i++)
  {
    TexMtxInfo info;
    info.hex = xf_word(offsetof(XFMemory, texMtxInfo) + 4 * i);
    if (info.sourcerow > SourceRow::Tex7)
      return false;
  }
  return true;
}

// The state's pipeline on this machine. Changes the global GX state: call under a StateSwap.
VideoCommon::SerializedGXPipelineUid PipelineOf(const DrawState& d)
{
  std::memcpy(static_cast<void*>(&bpmem), d.bp.data(), sizeof(BPMemory));
  std::memcpy(reinterpret_cast<u8*>(&xfmem) + 4 * 0x1000, d.xf.data(), XF_REGISTERS_SIZE);
  VertexLoaderManager::g_current_components = d.components;
  return PipelineOfState(d.decl, DrawnPrimitive(d.prim));
}

// Template file, after the header: "T ..." templates, "V ..." vertex formats, "E STATE" engine pipelines (DrawState
// text; their UIDs are made here, like the rest), and "K KIND MODEL..." lines: the model
// keys a material of that kind (MREA = area geometry, CMDL = models) is drawn with; a kind with no K line may use any.
// Prime 3 (tools/shaders/mp3list.py), whose materials hold no register settings: "F TYPE..." the game's fog types, "B BPHEX
// XFHEX" a scene's GX state (numbered from 0), "S VTXFLAGS PRIM FOGTYPES BASES REGISTERS" one material's settings, to be written
// over each of those states (comma lists; REGISTERS: "RR:VALUE" or "RR:VALUE:MASK", a BP register, or "xRR:..." XF 0x1000 + RR).
// Last line: "Z N", N the number of lines between the header and it (a cut file is refused).
// First line of a template file: the layout the BP/XF dumps and vertex declarations were taken with.
std::string TemplateHeader()
{
  // ("uid 8" is part of format 4's name: GX states do not depend on the UID version)
  return fmt::format("H phrlistgen 4 bp {} xf {} decl {} uid 8", sizeof(BPMemory), sizeof(XFMemory),
                     sizeof(PortableVertexDeclaration));
}

// --- capture (PHR_LISTGEN_CAPTURE=FILE): one template per kind and drawing context, and each material vertex-flag value's
// vertex formats. Lines: "T MODEL MATFLAGS TAIL TAILGENS N DRAWN GENS DRAWNGENS PRIM BPHEX XFHEX" and
// "V VTXFLAGS COMPONENTS DECLHEX".
struct Capture
{
  FILE* f = nullptr;
  std::set<std::string> contexts, vtx;
  // "P KEYHEX LISTED STATE" for every pipeline drawn (LISTED: 1 if this start's generated list has it; STATE: DrawState
  // text), "M KEYHEX" for those drawn from a material as is (PC, PHR_LISTGEN_CHECK). The engine list is P minus M over
  // all captures (effects, HUD, visor passes, the rewriting rules). A state that does not give the drawn pipeline back
  // is written as "X KEYHEX STATE" instead (STATE with every BP register).
  std::set<std::string> material, listed;
  std::map<VideoCommon::GXPipelineUid, u32> drawn;  // -> the number of its P or X line
  VideoCommon::GXPipelineUid last;  // most draws repeat the pipeline of the one before
};
Capture& Cap()
{
  static Capture* const c = new Capture;
  return *c;
}

// What a template holds besides the material: the pixel shader UID without the material's part, the states, the engine's
// appended stages and texgens.
std::string Context(const VideoCommon::GXPipelineUid& a, u32 n, u32 drawn, u32 gens, u32 drawn_gens)
{
  pixel_shader_uid_data r = *a.ps_uid.GetUidData();
  std::memset(r.stagehash, 0, sizeof(r.stagehash));
  r.genMode_numtevstages = 0;
  r.genMode_numtexgens = 0;
  r.texMtxInfo_n_projection = 0;
  std::string out = Hex(&r, sizeof(r)) + fmt::format(" {:08x} {:08x} {:08x}", a.blending_state.hex, a.depth_state.hex,
                                                     a.rasterization_state.hex);
  for (u32 j = n; j < drawn; j++)
  {
    const StageRegs g = GetStage(bpmem, j);
    out += fmt::format(" {:x},{:x},{},{},{},{},{},{}", g.cc, g.ac, g.texmap, g.texcoord, g.enable, g.colorchan, g.kc, g.ka);
  }
  for (u32 j = gens; j < drawn_gens; j++)
    out += fmt::format(" g{:x},{:x}", xfmem.texMtxInfo[j].hex, xfmem.postMtxInfo[j].hex);
  return out;
}

void CaptureDraw(const std::string& model, const Material& m, u32 n, u32 drawn, u32 gens, u32 drawn_gens,
                 const VideoCommon::GXPipelineUid& actual)
{
  Capture& cap = Cap();
  if (!cap.f)
    return;
  const std::string ctx = fmt::format("{} {:x} {} {} ", model, m.flags, drawn - n, drawn_gens - gens) +
                          Context(actual, n, drawn, gens, drawn_gens);
  if (cap.contexts.insert(ctx).second)
  {
    fmt::print(cap.f, "T {} {:x} {} {} {} {} {} {} {} {} {}\n", model, m.flags, drawn - n, drawn_gens - gens, n, drawn,
               gens, drawn_gens, static_cast<u32>(g_vertex_manager->GetCurrentPrimitiveType()),
               Hex(&bpmem, sizeof(BPMemory)), Hex(&xfmem, sizeof(XFMemory)));
  }
  if (actual.vertex_format)
  {
    const PortableVertexDeclaration& decl = actual.vertex_format->GetVertexDeclaration();
    const std::string v = fmt::format("V {:x} {:x} {}", m.vtx, VertexLoaderManager::g_current_components,
                                      Hex(&decl, sizeof(decl)));
    if (cap.vtx.insert(v).second)
      fmt::print(cap.f, "{}\n", v);
  }
  std::fflush(cap.f);
}

// --- generator (PHR_LISTGEN_GEN=MATERIALS,TEMPLATES,OUT; PC test): runs once at the first draw, then every drawn pipeline
// is looked up in the generated list (coverage written to OUT).
// Material flag bits that select a template group (see Gen::flag_mask).
constexpr u32 DEFAULT_FLAG_MASK = 0x4B0;

struct GenTemplate
{
  std::string model;
  u32 flags = 0, prim = 0;
  TemplateCounts c;
  std::vector<u8> bp, xf;
};
struct VtxOption
{
  u32 components = 0;
  PortableVertexDeclaration decl{};
};
struct Gen
{
  bool on = false, done = false;
  // Material flag bits that select a template. Measured (2026-12-14): only 0x10 (transparent), 0x20 (alpha test) and
  // 0x80 (depth write) change the drawing context; the others only change the TEV stages, which the material supplies.
  // 0x400 (indirect texture stage) too, so indirect materials only get indirect templates (review finding 4).
  u32 flag_mask = DEFAULT_FLAG_MASK;
  std::string materials, templates, out_path;
  FILE* out = nullptr;
  std::set<std::string> list;
  std::set<std::string> drawn_seen, material_seen;
  u32 drawn = 0, covered = 0, material_drawn = 0, material_covered = 0;
};
Gen& Gn()
{
  static Gen* const g = [] {
    auto* x = new Gen;
    const auto parts = std::string(PrimeRecomp::Setting("PHR_LISTGEN_GEN", ""));
    const size_t c1 = parts.find(','), c2 = c1 == std::string::npos ? c1 : parts.find(',', c1 + 1);
    if (c2 != std::string::npos)
    {
      x->on = true;
      x->materials = parts.substr(0, c1);
      x->templates = parts.substr(c1 + 1, c2 - c1 - 1);
      x->out_path = parts.substr(c2 + 1);
      x->out = std::fopen(x->out_path.c_str(), "w");
      x->flag_mask = static_cast<u32>(std::strtoul(PrimeRecomp::Setting("PHR_LISTGEN_MASK", "4b0").c_str(), nullptr, 16));
    }
    return x;
  }();
  return *g;
}

std::string Key(const VideoCommon::SerializedGXPipelineUid& u)
{
  return std::string(reinterpret_cast<const char*>(&u), sizeof(u));
}

std::string KeyOf(const VideoCommon::GXPipelineUid& a)
{
  VideoCommon::SerializedGXPipelineUid u;
  std::memset(static_cast<void*>(&u), 0, sizeof(u));
  if (a.vertex_format)
    u.vertex_decl = a.vertex_format->GetVertexDeclaration();
  u.vs_uid = a.vs_uid;
  u.gs_uid = a.gs_uid;
  u.ps_uid = a.ps_uid;
  u.rasterization_state_bits = a.rasterization_state.hex;
  u.depth_state_bits = a.depth_state.hex;
  u.blending_state_bits = a.blending_state.hex;
  return Key(u);
}

bool ParseU32(std::string_view s, int base, u32* out);

// The numbers of a comma list. Empty if it does not parse.
std::vector<u32> ParseList(std::string_view s, int base)
{
  std::vector<u32> out;
  for (size_t p = 0; p <= s.size();)
  {
    const size_t e = std::min(s.find(',', p), s.size());
    u32 v = 0;
    if (!ParseU32(s.substr(p, e - p), base, &v))
      return {};
    out.push_back(v);
    p = e + 1;
  }
  return out;
}

// An S line
struct RegisterSetup
{
  struct Register
  {
    bool xf = false;
    u32 index = 0, value = 0, mask = 0;
  };
  u32 vtx = 0, prim = 0;
  std::vector<u32> fogs, bases;
  std::vector<Register> registers;
};

bool ValidFogType(u32 t)
{
  return t == 0 || t == 2 || (t >= 4 && t <= 7);
}

// f: the line's six fields
bool ParseSetup(const std::vector<std::string>& f, RegisterSetup* out)
{
  if (!ParseU32(f[1], 16, &out->vtx) || !ParseU32(f[2], 10, &out->prim) ||
      out->prim > static_cast<u32>(PrimitiveType::TriangleStrip))
    return false;
  out->fogs = ParseList(f[3], 10);
  out->bases = ParseList(f[4], 10);
  const std::string_view s = f[5];
  for (size_t p = 0; p <= s.size();)
  {
    const size_t e = std::min(s.find(',', p), s.size());
    std::string_view t = s.substr(p, e - p);
    p = e + 1;
    RegisterSetup::Register r;
    r.xf = !t.empty() && t[0] == 'x';
    if (r.xf)
      t.remove_prefix(1);
    const size_t c1 = t.find(':');
    if (c1 == std::string_view::npos)
      return false;
    const size_t c2 = t.find(':', c1 + 1);
    r.mask = r.xf ? 0xFFFFFFFF : 0xFFFFFF;
    if (!ParseU32(t.substr(0, c1), 16, &r.index) ||
        !ParseU32(t.substr(c1 + 1, c2 == std::string_view::npos ? c2 : c2 - c1 - 1), 16, &r.value) ||
        (c2 != std::string_view::npos && !ParseU32(t.substr(c2 + 1), 16, &r.mask)))
      return false;
    if (r.xf ? r.index >= XF_REGISTERS_SIZE / 4 : (r.index >= sizeof(BPMemory) / 4 || !BpRegisterMatters(r.index)))
      return false;
    out->registers.push_back(r);
  }
  return !out->fogs.empty() && std::all_of(out->fogs.begin(), out->fogs.end(), ValidFogType) && !out->bases.empty();
}

// The set-up over a scene's state, into the global GX state: call under a StateSwap. False: the result is not a valid state.
bool ApplySetup(const RegisterSetup& s, const DrawState& base)
{
  u8* const bp = reinterpret_cast<u8*>(&bpmem);
  u8* const xf = reinterpret_cast<u8*>(&xfmem) + 4 * 0x1000;
  std::memcpy(bp, base.bp.data(), sizeof(BPMemory));
  std::memcpy(xf, base.xf.data(), XF_REGISTERS_SIZE);
  for (const RegisterSetup::Register& r : s.registers)
  {
    u8* const p = (r.xf ? xf : bp) + 4 * r.index;
    u32 v;
    std::memcpy(&v, p, sizeof(v));
    v = (v & ~r.mask) | (r.value & r.mask);
    std::memcpy(p, &v, sizeof(v));
  }
  return ValidRegisters(bp, xf);
}

bool ParseU32(std::string_view s, int base, u32* out)
{
  const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), *out, base);
  return ec == std::errc() && p == s.data() + s.size() && !s.empty();
}

// The list: every material (MATERIALS: "KIND HEX" lines) over every template of its group and model keys, plus the engine
// pipelines (TEMPLATES, format TemplateHeader()). Keys are serialized UIDs. False (with the reason) if nothing could be made.
bool GenerateKeys(const std::string& materials_path, const std::string& templates_path, u32 flag_mask,
                  std::set<std::string>* list, std::string* report)
{
  // The UIDs depend on the video config (review 2026-12-14, finding 3): refuse a state that cannot match play.
  const ShaderHostConfig host = g_shader_cache ? g_shader_cache->GetHostConfig() : ShaderHostConfig::GetCurrent();
  std::string refuse;
  if (!host.phr_uniform_lighting)
    refuse = "uniform lighting is off (the vertex shaders would vary with the scene lights)";
  else if (g_ActiveConfig.bBBoxEnable && !g_bounding_box)
    refuse = "bounding box is enabled but no backend is up";
  if (!refuse.empty())
  {
    *report = "not generated: " + refuse;
    return false;
  }

  std::vector<GenTemplate> templates;
  std::multimap<u32, VtxOption> vtx;
  bool header_ok = false, complete = false;
  u32 rejected = 0, body_lines = 0;
  std::map<std::string, std::set<std::string>> kind_models;
  std::vector<DrawState> engine, bases;
  std::vector<RegisterSetup> setups;
  std::vector<u32> fog_types = {static_cast<u32>(FogType::Off), static_cast<u32>(FogType::Linear), static_cast<u32>(FogType::Exp)};
  {
    std::ifstream in(templates_path);
    std::string line;
    bool first = true;
    while (!complete && std::getline(in, line))
    {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      if (first)
      {
        first = false;
        header_ok = line == TemplateHeader();
        if (!header_ok)
          break;
        continue;
      }
      std::vector<std::string> f;
      size_t p = 0;
      while (p < line.size())
      {
        const size_t e = line.find(' ', p);
        f.push_back(line.substr(p, e == std::string::npos ? std::string::npos : e - p));
        if (e == std::string::npos)
          break;
        p = e + 1;
      }
      if (f.size() == 2 && f[0] == "Z")
      {
        u32 count = 0;
        if (!ParseU32(f[1], 10, &count) || count != body_lines)
          break;
        complete = true;
        continue;
      }
      body_lines++;
      if (f.size() == 12 && f[0] == "T")
      {
        GenTemplate t;
        u32 tail = 0, tail_gens = 0;
        t.model = f[1];
        const bool parsed = ParseU32(f[2], 16, &t.flags) && ParseU32(f[3], 10, &tail) &&
                            ParseU32(f[4], 10, &tail_gens) && ParseU32(f[5], 10, &t.c.n) &&
                            ParseU32(f[6], 10, &t.c.drawn) && ParseU32(f[7], 10, &t.c.gens) &&
                            ParseU32(f[8], 10, &t.c.drawn_gens) && ParseU32(f[9], 10, &t.prim);
        t.bp = Unhex(f[10]);
        t.xf = Unhex(f[11]);
        // XF: whole, or only its registers (from word 0x1000: the matrices and lights do not reach a UID)
        if (t.xf.size() == XF_REGISTERS_SIZE)
          t.xf.insert(t.xf.begin(), sizeof(XFMemory) - XF_REGISTERS_SIZE, 0);
        if (parsed && t.c.Valid() && tail == t.c.drawn - t.c.n && tail_gens == t.c.drawn_gens - t.c.gens &&
            t.prim <= static_cast<u32>(PrimitiveType::TriangleStrip) && t.bp.size() == sizeof(BPMemory) &&
            t.xf.size() == sizeof(XFMemory) && ValidRegisters(t.bp.data(), t.xf.data() + 4 * 0x1000))
          templates.push_back(std::move(t));
        else
          rejected++;
      }
      else if (f.size() == 6 && f[0] == "E")
      {
        DrawState d;
        const std::vector<u8> decl = Unhex(f[3]);
        d.bp = Unhex(f[4]);
        d.xf = Unhex(f[5]);
        if (ParseU32(f[1], 10, &d.prim) && d.prim <= static_cast<u32>(PrimitiveType::TriangleStrip) &&
            ParseU32(f[2], 16, &d.components) && decl.size() == sizeof(d.decl) && d.bp.size() == sizeof(BPMemory) &&
            d.xf.size() == XF_REGISTERS_SIZE && ValidRegisters(d.bp.data(), d.xf.data()))
          std::memcpy(static_cast<void*>(&d.decl), decl.data(), sizeof(d.decl));  // (else it stays invalid: no stride)
        if (ValidDecl(d.decl))
          engine.push_back(std::move(d));
        else
          rejected++;
      }
      else if (f.size() >= 2 && f[0] == "F")
      {
        std::vector<u32> types(f.size() - 1);
        bool ok = true;
        for (size_t i = 0; i < types.size(); i++)
          ok &= ParseU32(f[i + 1], 10, &types[i]) && ValidFogType(types[i]);
        if (ok)
          fog_types = types;
        else
          rejected++;
      }
      else if (f.size() == 3 && f[0] == "B")
      {
        DrawState d;
        d.bp = Unhex(f[1]);
        d.xf = Unhex(f[2]);
        if (d.bp.size() != sizeof(BPMemory) || d.xf.size() != XF_REGISTERS_SIZE)
        {
          d.bp.clear();  // (kept, as the lines are numbered: no set-up may use it)
          rejected++;
        }
        bases.push_back(std::move(d));
      }
      else if (f.size() == 6 && f[0] == "S")
      {
        RegisterSetup s;
        if (ParseSetup(f, &s))
          setups.push_back(std::move(s));
        else
          rejected++;
      }
      else if (f.size() >= 3 && f[0] == "K")
      {
        auto& keys = kind_models[f[1]];
        for (size_t i = 2; i < f.size(); i++)
          keys.insert(f[i]);
      }
      else if (f.size() == 4 && f[0] == "V")
      {
        VtxOption o;
        u32 flags = 0;
        const std::vector<u8> d = Unhex(f[3]);
        if (ParseU32(f[1], 16, &flags) && ParseU32(f[2], 16, &o.components) && d.size() == sizeof(o.decl))
        {
          std::memcpy(static_cast<void*>(&o.decl), d.data(), sizeof(o.decl));
        }
        if (ValidDecl(o.decl))
          vtx.emplace(flags, o);
        else
          rejected++;
      }
      else
        rejected++;
    }
  }
  if (!header_ok)
  {
    *report = fmt::format("not generated: no template file, or its header is not \"{}\"", TemplateHeader());
    return false;
  }
  if (!complete)
  {
    *report = fmt::format("not generated: the template file is cut off ({} lines, no matching end line)", body_lines);
    return false;
  }
  // Materials (one hex line each), reduced to what reaches the registers.
  std::map<std::string, std::pair<Material, std::set<std::string>>> materials;
  u32 lines = 0, bad = 0;
  if (!materials_path.empty())
  {
    std::ifstream in(materials_path);
    std::string line;
    while (std::getline(in, line))
    {
      if (line.rfind("M ", 0) == 0)
        continue;  // the file's header (ShaderMaterials.h)
      lines++;
      std::string kind;
      if (const size_t sp = line.find(' '); sp != std::string::npos)
      {
        kind = line.substr(0, sp);
        line = line.substr(sp + 1);
      }
      const std::vector<u8> d = Unhex(line);
      Material m;
      if (!ParseMaterial(d.data(), d.size(), &m))
      {
        bad++;
        continue;
      }
      const std::string sig = Signature(m);
      auto& entry = materials.try_emplace(sig, std::move(m), std::set<std::string>{}).first->second;
      // "CMDL+MREA" -> both kinds; no kind -> "" (any model key).
      for (size_t p0 = 0; p0 <= kind.size();)
      {
        const size_t e = kind.find('+', p0);
        entry.second.insert(kind.substr(p0, e == std::string::npos ? std::string::npos : e - p0));
        if (e == std::string::npos)
          break;
        p0 = e + 1;
      }
    }
  }

  const StateSwap swap;
  u32 no_template = 0, no_vtx = 0, unsupported = 0;
  for (const auto& [sig, entry] : materials)
  {
    const Material& m = entry.first;
    // The model keys this material can be drawn with: the union over its kinds (any kind without a K line: all).
    bool any_model = false;
    std::set<std::string> models;
    for (const std::string& k : entry.second)
    {
      const auto it = kind_models.find(k);
      if (it == kind_models.end())
        any_model = true;
      else
        models.insert(it->second.begin(), it->second.end());
    }
    bool any_t = false;
    const auto [vb, ve] = vtx.equal_range(m.vtx);
    if (vb == ve)
    {
      no_vtx++;
      continue;
    }
    bool ok = true;
    for (const TexGen& t : m.texgens)
      ok &= t.supported;
    if (!ok)
    {
      unsupported++;
      continue;
    }
    for (const GenTemplate& t : templates)
    {
      if ((t.flags & flag_mask) != (m.flags & flag_mask) || !t.c.Fits(m) ||
          (!any_model && !models.count(t.model)))
        continue;
      if (!ApplyTemplate(m, *reinterpret_cast<const BPMemory*>(t.bp.data()),
                         *reinterpret_cast<const XFMemory*>(t.xf.data()), t.c))
        continue;
      any_t = true;
      const PrimitiveType prim = DrawnPrimitive(t.prim);
      for (auto it = vb; it != ve; ++it)
      {
        VertexLoaderManager::g_current_components = it->second.components;
        list->insert(Key(PipelineOfState(it->second.decl, prim)));
      }
    }
    if (!any_t)
      no_template++;
  }
  const size_t generated = list->size();
  for (const DrawState& d : engine)
    list->insert(Key(PipelineOf(d)));
  // Fog is the area's, not the effect's: what was seen in one fog type is drawn in the others elsewhere. Pipelines without
  // fog are mostly drawn without it everywhere (HUD, glows), so only the fogged ones get all the types the game uses.
  const size_t seen = list->size();
  {
    std::vector<std::string> fogged;
    const auto fog_of = [](VideoCommon::SerializedGXPipelineUid* u) { return u->ps_uid.GetUidData(); };
    for (const std::string& k : *list)
    {
      VideoCommon::SerializedGXPipelineUid u;
      std::memcpy(static_cast<void*>(&u), k.data(), sizeof(u));
      if (fog_of(&u)->fog_fsel != FogType::Off)
        fogged.push_back(k);
    }
    for (const std::string& k : fogged)
    {
      VideoCommon::SerializedGXPipelineUid u;
      std::memcpy(static_cast<void*>(&u), k.data(), sizeof(u));
      for (const u32 type : fog_types)
      {
        fog_of(&u)->fog_fsel = static_cast<FogType>(type);
        list->insert(Key(u));
      }
    }
  }
  // Set-ups (S lines) name their own fog types: those of the areas the material is in.
  const size_t others = list->size();
  u32 no_format = 0, invalid = 0;
  for (const RegisterSetup& s : setups)
  {
    const auto [vb, ve] = vtx.equal_range(s.vtx);
    no_format += vb == ve;
    for (const u32 b : s.bases)
    {
      if (b >= bases.size() || bases[b].bp.empty() || !ApplySetup(s, bases[b]))
      {
        invalid++;
        continue;
      }
      const bool fogged = bpmem.fog.c_proj_fsel.fsel != FogType::Off;
      for (const u32 type : fogged ? s.fogs : std::vector<u32>{static_cast<u32>(FogType::Off)})
      {
        bpmem.fog.c_proj_fsel.fsel = static_cast<FogType>(type);
        for (auto it = vb; it != ve; ++it)
        {
          VertexLoaderManager::g_current_components = it->second.components;
          list->insert(Key(PipelineOfState(it->second.decl, DrawnPrimitive(s.prim))));
        }
      }
    }
  }
  {
    *report = fmt::format("engine list: {} pipelines ({} new beyond the generated {})\n", engine.size(),
                          seen - generated, generated);
    *report += fmt::format("{} more from the other fog types; ", others - seen);
    if (!setups.empty())
    {
      *report += fmt::format("{} register set-ups over {} scene states: {} pipelines ({} without a vertex format, {} not valid); ",
                             setups.size(), bases.size(), list->size() - others, no_format, invalid);
    }
    *report += fmt::format("config fingerprint {:016x}; {} template file lines rejected\n", ConfigFingerprint(), rejected);
    *report += fmt::format(
               "generated (flag mask {:x}): {} material lines ({} not parsed), {} distinct material setups, {} templates, {} vertex "
               "options; {} setups without a template for their flags, {} without a vertex format, {} unsupported "
               "texgens; {} pipelines\n",
               flag_mask, lines, bad, materials.size(), templates.size(), vtx.size(), no_template, no_vtx, unsupported,
               list->size());
  }
  return true;
}
void Generate(Gen& g)
{
  std::string report;
  GenerateKeys(g.materials, g.templates, g.flag_mask, &g.list, &report);
  // PHR_LISTGEN_DUMP=FILE: the list as sorted hex keys (to compare template files, e.g. trimmed against full)
  if (const std::string dump = PrimeRecomp::Setting("PHR_LISTGEN_DUMP", ""); !dump.empty())
  {
    if (FILE* f = std::fopen(dump.c_str(), "w"))
    {
      for (const std::string& k : g.list)
        fmt::print(f, "{}\n", Hex(k.data(), k.size()));
      std::fclose(f);
    }
  }
  if (g.out)
  {
    fmt::print(g.out, "{}\n", report);
    std::fflush(g.out);
  }
}
}  // namespace

std::string Signature(const Material& m)
{
  std::string sig = fmt::format("{:x} {:x}", m.flags, m.vtx);
  for (const Stage& s : m.stages)
    sig += fmt::format(" {:x},{:x},{},{},{},{},{},{}", s.cc, s.ac, s.texmap, s.texcoord, s.enable, s.colorchan, s.kcsel,
                       s.kasel);
  for (const TexGen& t : m.texgens)
    sig += fmt::format(" g{},{},{},{},{},{},{}", t.stq, t.abc1, t.type, t.row, t.post, t.normalize, t.supported);
  return sig;
}

bool GenerateList(const std::string& materials_path, const std::string& templates_path,
                  std::vector<VideoCommon::SerializedGXPipelineUid>* out, std::string* report)
{
  std::set<std::string> keys;
  const bool ok = GenerateKeys(materials_path, templates_path, DEFAULT_FLAG_MASK, &keys, report);
  out->clear();
  out->reserve(keys.size());
  for (const std::string& k : keys)
  {
    VideoCommon::SerializedGXPipelineUid u;
    std::memcpy(static_cast<void*>(&u), k.data(), sizeof(u));
    out->push_back(u);
  }
  return ok;
}

void StartCapture(const std::vector<VideoCommon::SerializedGXPipelineUid>& listed)
{
  Capture& cap = Cap();
  if (cap.f)
    std::fclose(cap.f);
  cap = Capture{};
      std::string path = PrimeRecomp::Setting("PHR_LISTGEN_CAPTURE", "");
      if (path == "1")  // a new file per start in the user folder (the Thor: Config/PrimeRecomp.txt)
      {
        const auto now = std::chrono::system_clock::now().time_since_epoch();
        path = fmt::format("{}PrimeRecomp/shaders/capture_{}.txt", File::GetUserPath(D_USER_IDX),
                           std::chrono::duration_cast<std::chrono::seconds>(now).count());
        File::CreateFullPath(path);
      }
      if (!path.empty())
      {
        cap.f = std::fopen(path.c_str(), "w");
  #ifdef ANDROID
        __android_log_print(ANDROID_LOG_INFO, "PrimeRecomp", "Pipeline capture: %s%s", path.c_str(),
                            cap.f ? "" : " (cannot be written)");
  #endif
      }
      if (cap.f)
      {
        fmt::print(cap.f, "{}\n", TemplateHeader());
        std::fflush(cap.f);
      }
  if (cap.f)
  {
    for (const auto& u : listed)
      cap.listed.insert(Key(u));
  }
}

void NoteListed(const std::vector<VideoCommon::SerializedGXPipelineUid>& listed)
{
  Capture& cap = Cap();
  if (!cap.f)
    return;
  for (const auto& u : listed)
    cap.listed.insert(Key(u));
}

void OnDraw(const VideoCommon::GXPipelineUid& actual)
{
  if (Capture& cap = Cap(); cap.f)
  {
    if (actual.vertex_format && !(actual == cap.last))
    {
      cap.last = actual;
      if (cap.drawn.emplace(actual, static_cast<u32>(cap.drawn.size() + 1)).second)
      {
        const std::string k = KeyOf(actual);
        const PortableVertexDeclaration& decl = actual.vertex_format->GetVertexDeclaration();
        const DrawState d = CurrentDrawState(decl);
        std::string made;
        {
          const StateSwap swap;
          made = Key(PipelineOf(d));
        }
        const std::string key = Hex(k.data(), k.size());
        if (made == k && ValidDecl(d.decl) && ValidRegisters(d.bp.data(), d.xf.data()))
          fmt::print(cap.f, "P {} {} {}\n", key, cap.listed.count(k), Text(d));
        else
          fmt::print(cap.f, "X {} {}\n", key, Text(CurrentDrawState(decl, true)));
        std::fflush(cap.f);
      }
    }
  }
  Gen& g = Gn();
  if (!g.on)
    return;
  if (!g.done)
  {
    g.done = true;
    Generate(g);
  }
  const std::string k = KeyOf(actual);
  if (g.drawn_seen.insert(k).second)
  {
    g.drawn++;
    if (g.list.count(k))
      g.covered++;
    if (g.out)
    {
      fmt::print(g.out, "drawn {} covered {} | material-made drawn {} covered {}\n", g.drawn, g.covered,
                 g.material_drawn, g.material_covered);
      std::fflush(g.out);
    }
  }
}

void NoteCall(u32 id, std::string_view key)
{
  Check& c = Ck();
  if (!c.f)
    return;
  std::lock_guard lock(c.mutex);
  c.calls.emplace(id, std::string(key));
}

u32 CaptureIndex(const VideoCommon::GXPipelineUid& actual)
{
  const Capture& cap = Cap();
  const auto it = cap.drawn.find(actual);
  return it == cap.drawn.end() ? 0 : it->second;
}

bool CheckEnabled()
{
  return Ck().f != nullptr;
}

void CheckDraw(u32 mark, const VideoCommon::GXPipelineUid& actual)
{
  Check& c = Ck();
  if (!c.f)
    return;
  std::string key;
  {
    std::lock_guard lock(c.mutex);
    const auto it = c.calls.find(mark);
    if (it == c.calls.end())
      return;
    key = it->second;
  }
  const size_t space = key.find(' ');
  if (space == std::string::npos)
    return;
  const std::vector<u8> bytes = Unhex(std::string_view(key).substr(space + 1));
  Material m;
  static const int game = std::atoi(PrimeRecomp::Setting("PHR_LISTGEN_GAME", "1").c_str());
  if (!ParseMaterial(bytes.data(), bytes.size(), &m, game))
  {
    if (c.seen.insert(fmt::format("bad {}", mark)).second)
      fmt::print(c.f, "{} parse-failed\n", mark);
    return;
  }

  // The live state must give the drawn UIDs (the flush happens before a register write takes effect).
  const PixelShaderUid ps_live = GetPixelShaderUid();
  const VertexShaderUid vs_live = GetVertexShaderUid();
  const bool sane = ps_live == actual.ps_uid && vs_live == actual.vs_uid;

  // The material written over the live state.
  PixelShaderUid ps_new;
  VertexShaderUid vs_new;
  {
    const StateSwap swap;
    Apply(m, bpmem, xfmem);
    ps_new = GetPixelShaderUid();
    vs_new = GetVertexShaderUid();
  }

  const pixel_shader_uid_data* a = actual.ps_uid.GetUidData();
  const pixel_shader_uid_data* b = ps_new.GetUidData();
  const u32 n = static_cast<u32>(m.stages.size()), drawn = a->genMode_numtevstages + 1;
  std::string line = fmt::format("{} mat {} drawn {} texgens {}/{} sane {} ps {} vs {}", mark, n, drawn,
                                 m.texgens.size(), actual.vs_uid.GetUidData()->numTexGens, sane ? 1 : 0,
                                 ps_new == actual.ps_uid ? 1 : 0, vs_new == actual.vs_uid ? 1 : 0);
  if (!(ps_new == actual.ps_uid))
  {
    // Which stages differ, and whether anything outside the stages does.
    pixel_shader_uid_data ra = *a, rb = *b;
    std::memset(ra.stagehash, 0, sizeof(ra.stagehash));
    std::memset(rb.stagehash, 0, sizeof(rb.stagehash));
    line += fmt::format(" rest {}", std::memcmp(&ra, &rb, sizeof(ra)) == 0 ? "same" : "differs");
    for (u32 i = 0; i < std::min<u32>(drawn, 16); i++)
    {
      if (std::memcmp(&a->stagehash[i], &b->stagehash[i], sizeof(a->stagehash[i])) != 0)
        line += fmt::format(" s{} {} -> {}", i, StageText(*a, i), StageText(*b, i));
    }
  }
  if (!(vs_new == actual.vs_uid))
  {
    const vertex_shader_uid_data* va = actual.vs_uid.GetUidData();
    const vertex_shader_uid_data* vb = vs_new.GetUidData();
    for (u32 i = 0; i < 8; i++)
    {
      if (va->texMtxInfo[i].sourcerow != vb->texMtxInfo[i].sourcerow ||
          va->texMtxInfo[i].inputform != vb->texMtxInfo[i].inputform ||
          va->postMtxInfo[i].index != vb->postMtxInfo[i].index ||
          va->postMtxInfo[i].normalize != vb->postMtxInfo[i].normalize)
      {
        line += fmt::format(" t{} {}.{}.p{}.{} -> {}.{}.p{}.{}", i, static_cast<u32>(va->texMtxInfo[i].inputform),
                            static_cast<u32>(va->texMtxInfo[i].sourcerow), u32{va->postMtxInfo[i].index},
                            u32{va->postMtxInfo[i].normalize}, static_cast<u32>(vb->texMtxInfo[i].inputform),
                            static_cast<u32>(vb->texMtxInfo[i].sourcerow), u32{vb->postMtxInfo[i].index},
                            u32{vb->postMtxInfo[i].normalize});
      }
    }
    if (va->texMtxInfo_n_projection != vb->texMtxInfo_n_projection)
      line += fmt::format(" proj {:x} -> {:x}", va->texMtxInfo_n_projection, vb->texMtxInfo_n_projection);
  }
  if (c.seen.insert(line).second)
  {
    fmt::print(c.f, "{}\n", line);
    std::fflush(c.f);
  }
  if (!(ps_new == actual.ps_uid && vs_new == actual.vs_uid) || drawn < n)
    return;  // not drawn from this material as is (another draw under the same call, or a rewriting rule)

  // Template reuse: predict this draw from the first draw of the same kind made with another material.
  const u32 gens = static_cast<u32>(m.texgens.size()), drawn_gens = actual.vs_uid.GetUidData()->numTexGens;
  if (drawn_gens < gens)
    return;
  const std::string kind = fmt::format("model {} flags {:x} tail {} tailgens {}", key.substr(0, 2) + key.substr(4, 4),
                                       m.flags, drawn - n, drawn_gens - gens);
  CaptureDraw(key.substr(0, 2) + key.substr(4, 4), m, n, drawn, gens, drawn_gens, actual);
  if (Capture& cap = Cap(); cap.f)
  {
    const std::string k = KeyOf(actual);
    if (cap.material.insert(k).second)
    {
      fmt::print(cap.f, "M {}\n", Hex(k.data(), k.size()));
      std::fflush(cap.f);
    }
  }
  if (Gen& g = Gn(); g.on)
  {
    const std::string k = KeyOf(actual);
    if (g.material_seen.insert(k).second)
    {
      g.material_drawn++;
      if (g.list.count(k))
        g.material_covered++;
      else if (g.out)
        fmt::print(g.out, "missed material draw: {} n {} gens {}/{}\n", kind, n, gens, drawn_gens);
    }
  }
  auto [tit, fresh] = c.templates.try_emplace(kind);
  Template& t = tit->second;
  if (fresh)
  {
    t.bp = std::make_unique<u8[]>(sizeof(BPMemory));
    t.xf = std::make_unique<u8[]>(sizeof(XFMemory));
    std::memcpy(t.bp.get(), &bpmem, sizeof(BPMemory));
    std::memcpy(t.xf.get(), &xfmem, sizeof(XFMemory));
    t.mark = mark;
    t.n = n;
    t.drawn = drawn;
    t.gens = gens;
    t.drawn_gens = drawn_gens;
    return;
  }
  if (t.mark == mark)
    return;
  const BPMemory& tbp = *reinterpret_cast<const BPMemory*>(t.bp.get());
  const XFMemory& txf = *reinterpret_cast<const XFMemory*>(t.xf.get());
  PixelShaderUid ps_t;
  VertexShaderUid vs_t;
  BlendingState bs = {};
  DepthState ds = {};
  RasterizationState rs = {};
  {
    const StateSwap swap;
    if (!ApplyTemplate(m, tbp, txf, {t.n, t.drawn, t.gens, t.drawn_gens}))
      return;
    ps_t = GetPixelShaderUid();
    vs_t = GetVertexShaderUid();
    bs.Generate(bpmem);
    ds.Generate(bpmem);
    rs.Generate(bpmem, g_vertex_manager->GetCurrentPrimitiveType());
  }

  std::string x = fmt::format("x {} from {} {} ps {} vs {} blend {} depth {} raster {}", mark, t.mark, kind,
                              ps_t == actual.ps_uid ? 1 : 0, vs_t == actual.vs_uid ? 1 : 0,
                              bs == actual.blending_state ? 1 : 0, ds == actual.depth_state ? 1 : 0,
                              rs == actual.rasterization_state ? 1 : 0);
  if (!(ps_t == actual.ps_uid))
  {
    const pixel_shader_uid_data* p = ps_t.GetUidData();
    pixel_shader_uid_data ra = *a, rb = *p;
    std::memset(ra.stagehash, 0, sizeof(ra.stagehash));
    std::memset(rb.stagehash, 0, sizeof(rb.stagehash));
    x += fmt::format(" rest {}", std::memcmp(&ra, &rb, sizeof(ra)) == 0 ? "same" : "differs");
    if (std::memcmp(&ra, &rb, sizeof(ra)) != 0)
    {
      const u8* ba = reinterpret_cast<const u8*>(&ra);
      const u8* bb = reinterpret_cast<const u8*>(&rb);
      for (size_t i = 0; i < sizeof(ra); i++)
      {
        if (ba[i] != bb[i])
          x += fmt::format(" @{}:{:02x}>{:02x}", i, ba[i], bb[i]);
      }
    }
    for (u32 i = 0; i < std::min<u32>(drawn, 16); i++)
    {
      if (std::memcmp(&a->stagehash[i], &p->stagehash[i], sizeof(a->stagehash[i])) != 0)
        x += fmt::format(" s{} {} -> {}", i, StageText(*a, i), StageText(*p, i));
    }
  }
  if (!(bs == actual.blending_state))
    x += fmt::format(" blend {:08x}>{:08x}", actual.blending_state.hex, bs.hex);
  if (!(ds == actual.depth_state))
    x += fmt::format(" depth {:08x}>{:08x}", actual.depth_state.hex, ds.hex);
  if (c.seen.insert(x).second)
  {
    fmt::print(c.f, "{}\n", x);
    std::fflush(c.f);
  }
}
}  // namespace PhrListGen
