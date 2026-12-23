// Copyright 2026 Prime Recomp
// SPDX-License-Identifier: GPL-2.0-or-later

// Renderer step 5.3: the per-game pipeline list, made from the disc's materials. A material's GX registers (Prime 1
// format) are written over a copy of the GX state (a template), and Dolphin's own UID functions give the pipeline, so the
// list follows Dolphin's UID rules exactly.
//
// PC test aid PHR_LISTGEN_CHECK=FILE (with PHR_CALLLOG / PHR_CALLLOG_GPU): at each material draw, the material's registers
// are written over the live state and the UIDs compared with the drawn ones: proves the material -> register mapping.

#pragma once

#include <array>
#include <string>
#include <cstddef>
#include <string_view>
#include <vector>

#include "Common/CommonTypes.h"

struct BPMemory;
struct XFMemory;
namespace VideoCommon
{
struct GXPipelineUid;
struct SerializedGXPipelineUid;
}

namespace PhrListGen
{
struct Stage
{
  u32 cc = 0, ac = 0;        // BP colour / alpha combiner (without swaps)
  u8 texmap = 0, texcoord = 0;
  bool enable = false;       // reads a texture
  u8 colorchan = 7;          // tevorder RasColorChan
  u8 kcsel = 0, kasel = 0;
};
struct TexGen
{
  bool stq = false;          // projection (MTX3x4)
  bool abc1 = false;         // input form (position / normal sources)
  u8 type = 0;               // TexGenType
  u8 row = 0;                // SourceRow
  u8 post = 0;               // dual transform base row
  bool normalize = false;
  bool supported = true;
};
struct Material
{
  u32 flags = 0;
  u32 vtx = 0;               // vertex attribute flags
  u16 blend_dst = 0, blend_src = 0;
  u32 color_channels = 0;
  std::vector<Stage> stages;
  std::vector<TexGen> texgens;
};

// Prime 1 material (CMDL / MREA material set entry), or with game 2 a Prime 2 one: the same with two more words after the
// vertex attribute flags. False if it does not parse.
bool ParseMaterial(const u8* d, size_t size, Material* out, int game = 1);
// What of a material reaches the GX registers (materials with the same signature give the same pipelines).
std::string Signature(const Material& m);

// The device list (step 5.3): MATERIALS ("KIND HEX" lines, ShaderMaterials.cpp) over the TEMPLATES file (PC captures,
// shipped with the app), with Dolphin's UID functions under the live video config. An empty MATERIALS path: none, only what the
// TEMPLATES file holds (Prime 3). Call with no draw in flight (it swaps
// bpmem / xfmem). report: one or a few lines for the log. False (with the reason) if nothing could be made.
bool GenerateList(const std::string& materials_path, const std::string& templates_path,
                  std::vector<VideoCommon::SerializedGXPipelineUid>* out, std::string* report);
// At each game start, after the list is made: starts a new capture file if PHR_LISTGEN_CAPTURE is set (read here, so a
// change counts from the next game start, also in the same app process). listed: this start's generated lists, of all games.
void StartCapture(const std::vector<VideoCommon::SerializedGXPipelineUid>& listed);
// More generated pipelines after that start (the lists were made again for a changed graphics setting)
void NoteListed(const std::vector<VideoCommon::SerializedGXPipelineUid>& listed);
// Writes the material's stages over stages 0..n-1 and its texgens over texgens 0..m-1 (counts are not changed).
void Apply(const Material& m, BPMemory& bp, XFMemory& xf);

// PC test aid (PHR_CALLLOG): call id -> "MODELHEX MATERIALHEX" as the AOT core logs it.
void NoteCall(u32 id, std::string_view key);
bool CheckEnabled();
// PHR_LISTGEN_CAPTURE: the number of this pipeline's P or X line in the capture file (from 1; 0: not there).
u32 CaptureIndex(const VideoCommon::GXPipelineUid& actual);
// At a draw while call `mark` is current: the check described above.
void CheckDraw(u32 mark, const VideoCommon::GXPipelineUid& actual);
// The video config bits the generated UIDs depend on (host config, true colour, bounding box, UID version). A stored
// list is valid only while this is unchanged; regenerate when it changes.
u64 ConfigFingerprint();
// Every draw (PHR_LISTGEN_GEN): generates the list once, then counts how many drawn pipelines it holds.
void OnDraw(const VideoCommon::GXPipelineUid& actual);
}  // namespace PhrListGen
