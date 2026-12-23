// Copyright 2017 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>

namespace Common
{
const std::string& GetScmDescStr();
const std::string& GetScmBranchStr();
const std::string& GetScmRevStr();
const std::string& GetScmRevGitStr();
// Prime Recomp: a hash of the code that makes the shaders (CMake/PhrShaderSources.txt); marks the shader cache files
const std::string& GetShaderSourcesStr();
const std::string& GetUserAgentStr();
const std::string& GetScmDistributorStr();
const std::string& GetScmUpdateTrackStr();
const std::string& GetNetplayDolphinVer();
int GetScmCommitsAheadMaster();
#define EMULATOR_NAME "PrimeHack"
#define EMULATOR_VERSION "v1.0.9"
}  // namespace Common
