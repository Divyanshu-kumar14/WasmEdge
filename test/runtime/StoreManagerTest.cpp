// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/test/runtime/StoreManagerTest.cpp - Store tests ----------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains tests for the links between a store manager and its
/// module instances.
///
//===----------------------------------------------------------------------===//

#include "runtime/storemgr.h"

#include "common/errcode.h"
#include "runtime/instance/module.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <thread>

namespace {

using namespace WasmEdge;

// A module that counts its end in `Ends`.
Runtime::Instance::ModuleInstance *makeCounted(uint32_t &Ends) {
  return new Runtime::Instance::ModuleInstance(
      "m", &Ends, [](void *Data) { ++*static_cast<uint32_t *>(Data); });
}

TEST(StoreManagerTest, PendingModuleIsRefused) {
  // Test a registration of a module that its owner terminated while a holder
  // keeps it.
  //
  //   1.  A second store refuses the module and makes no entry.
  //   2.  The release of the holder ends the module once.
  uint32_t Ends = 0;
  Runtime::StoreManager First, Second;
  auto *const Mod = makeCounted(Ends);
  ASSERT_TRUE(First.registerModule(Mod));
  ASSERT_TRUE(Mod->addHolder());
  Mod->terminate();

  // 1. A second store refuses the module and makes no entry.
  const auto Res = Second.registerModule(Mod);
  ASSERT_FALSE(Res);
  EXPECT_EQ(Res.error(), ErrCode::Value::ModuleReleased);
  EXPECT_EQ(Second.getModuleListSize(), 0U);

  // 2. The release of the holder ends the module once.
  EXPECT_EQ(Ends, 0U);
  Mod->releaseHolder();
  EXPECT_EQ(Ends, 1U);
}

TEST(StoreManagerTest, RegistrationRacesRelease) {
  // Test a registration against the release of the owner. This is a
  // best-effort race.
  //
  //   1.  The registration succeeds or gives ModuleReleased.
  //   2.  The store has no entry after both.
  constexpr uint32_t Rounds = 2000;
  uint32_t Ends = 0;
  for (uint32_t Round = 0; Round < Rounds; ++Round) {
    Runtime::StoreManager Store;
    auto *const Mod = makeCounted(Ends);
    ASSERT_TRUE(Mod->addHolder());
    std::atomic<uint32_t> Arrived{0};
    const auto Meet = [&Arrived]() {
      Arrived.fetch_add(1);
      while (Arrived.load() < 2) {
        std::this_thread::yield();
      }
    };
    std::thread Releaser([&]() {
      Meet();
      Mod->terminate();
    });
    Meet();
    const auto Res = Store.registerModule(Mod);
    Releaser.join();
    // 1. The registration succeeds or gives ModuleReleased.
    if (!Res) {
      EXPECT_EQ(Res.error(), ErrCode::Value::ModuleReleased);
    }
    // 2. The store has no entry after both.
    EXPECT_EQ(Store.getModuleListSize(), 0U);
    Mod->releaseHolder();
    if (testing::Test::HasFailure()) {
      return;
    }
  }
  EXPECT_EQ(Ends, Rounds);
}

} // namespace
