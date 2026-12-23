// Copyright 2024 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <jni.h>

#include "Common/Logging/Log.h"
#include "Core/AchievementManager.h"
#include "UICommon/UICommon.h"
#include "jni/Host.h"

extern "C" {

JNIEXPORT void JNICALL
Java_org_dolphinemu_dolphinemu_utils_ActivityTracker_setBackgroundExecutionAllowedNative(
    JNIEnv*, jclass, jboolean allowed)
{
  // This is called with allowed == false when the app goes into the background.
  // We use this to stop continuously running background threads so we don't waste battery.

  INFO_LOG_FMT(CORE, "SetBackgroundExecutionAllowed {}", allowed);
  AchievementManager::GetInstance().SetBackgroundExecutionAllowed(allowed);
}

JNIEXPORT void JNICALL
Java_org_dolphinemu_dolphinemu_utils_ActivityTracker_flushUnsavedData(JNIEnv*, jclass)
{
  // Prime Recomp: no HostThreadLock. A game that is starting holds it until it has started (with "wait for shaders", most of a
  // minute when the driver's pipeline cache is lost), and this runs on the main thread when an activity stops: Android showed
  // "not responding". The only flush callback (State.cpp: wait for a save state being written) has its own lock, and this
  // must stay on the main thread, so the app does not go to the background in the middle of such a write.
  UICommon::FlushUnsavedData();
}
}
