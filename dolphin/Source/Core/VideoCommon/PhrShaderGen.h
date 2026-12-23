// SPDX-License-Identifier: GPL-2.0-or-later
// Prime Recomp renderer, step 1: material shaders in plain float math (notes/renderer-design.md).
// Replaces the integer TEV body of Dolphin's specialized pixel shaders when ShaderHostConfig::phr_float_materials is set
// (setting PHR_MATERIALS=1). Everything around the body (inputs, uniforms, alpha test, fog, depth, outputs) stays Dolphin's,
// so the two can be compared frame by frame on the same captures.
#pragma once

#include "Common/CommonTypes.h"

struct BPMemory;
struct pixel_shader_uid_data;
union ShaderHostConfig;
class ShaderCode;

namespace PhrShaderGen
{
// PHR_MATERIALS=1 (environment; on Android also Config/PrimeRecomp.txt)
bool Enabled();
// PHR_UNIFORM_LIGHT (default on): specialized vertex shaders take the whole lighting setup (channel controls, light masks,
// functions) from the constants, as the ubershaders do, so the scene's lights are not part of the vertex shader UID and
// the per-game shader list (renderer step 5.3) follows from the materials alone. Off with per-pixel lighting.
bool UniformLighting();
// PHR_CLEAN_TEV (default on): the pixel shader UID leaves out TEV settings the picture cannot depend on (RemoveUnusedTev).
bool CleanTev();
// The game sets only the registers an effect needs, so the rest keep what the draw before left there, and one effect shows up
// as many pipelines (notes/2026-12-15-step5.3-cold-start-thor.md). Follows the registers back from the output: a combiner
// whose result is never read becomes "prev = prev", and selectors of inputs that are not used become 0. The final alpha
// counts as read by the alpha test, blending with source alpha, logic ops and an alpha write that is not the constant one.
// bp: the state the UID was made from.
void RemoveUnusedTev(pixel_shader_uid_data* uid_data, const BPMemory& bp);
// Whether this material is covered; if not, Dolphin's integer body is used for it
bool Supports(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid_data);
// PHR_MATLOG=<file>: logs whether this material is covered (call once per generated shader)
void LogMaterial(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid_data);
// Writes the body of dolphin_process_emulated_fragment (same contract as Dolphin's WriteFragmentBody)
void WriteFragmentBody(const ShaderHostConfig& host_config, const pixel_shader_uid_data* uid_data, ShaderCode& out);
}  // namespace PhrShaderGen

// Dolphin's integer code for indirect texturing (PixelShaderGen.cpp), shared so that the float materials compute the
// same texture coordinates: the fixed-point coordinates fixpoint_uvN and indirect lookups iindtexN (expects int
// layer, tempcoord declared), and stage n's indirect op (sets int3 tevcoord; expects wrappedcoord, alphabump)
void PhrWriteIndirectLookups(ShaderCode& out, const pixel_shader_uid_data* uid_data);
void PhrWriteIndirectOp(ShaderCode& out, const pixel_shader_uid_data* uid_data, int n, u32 texcoord);
