// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string_view>

class ShaderCode;
enum class APIType;
union ShaderHostConfig;

namespace UberShader
{
// Vertex lighting
void WriteLightingFunction(ShaderCode& out);
void WriteVertexLighting(ShaderCode& out, APIType api_type, std::string_view world_pos_var,
                         std::string_view normal_var, std::string_view in_color_0_var,
                         std::string_view in_color_1_var, std::string_view out_color_0_var,
                         std::string_view out_color_1_var, bool direct_alpha_ambient = false);
// direct_alpha_ambient (Prime Recomp, specialized vertex shaders): the alpha ambient "from vertex" reads in_color_N.w
// as is: the specialized shader has already mapped the vertex colours and missing_color_value, so the ubershader's
// components test would pick a different colour for COL1-only and colourless vertices.
}  // namespace UberShader
