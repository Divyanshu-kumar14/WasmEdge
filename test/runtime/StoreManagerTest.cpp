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
#include <memory>
#include <string_view>
#include <thread>

namespace {

using namespace WasmEdge;
using namespace std::literals;

// A module that counts its end in `Ends`.
Runtime::Instance::ModuleInstance *makeCounted(uint32_t &Ends) {
  return new Runtime::Instance::ModuleInstance(
      "m", &Ends, [](void *Data) { ++*static_cast<uint32_t *>(Data); });
}

// Runs both functions at the same time, `Second` on the calling thread.
template <typename FirstT, typename SecondT>
void race(FirstT &&First, SecondT &&Second) {
  std::atomic<uint32_t> Arrived{0};
  const auto Meet = [&Arrived]() {
    Arrived.fetch_add(1);
    while (Arrived.load() < 2) {
      std::this_thread::yield();
    }
  };
  std::thread Other([&]() {
    Meet();
    First();
  });
  Meet();
  Second();
  Other.join();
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
    Expect<void> Res;
    race([&]() { Mod->terminate(); },
         [&]() { Res = Store.registerModule(Mod); });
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

TEST(StoreManagerTest, IdsAreExact) {
  // Test the ids of registrations.
  //
  //   1.  Two registrations have different ids that are not 0.
  //   2.  A removal with a wrong id removes nothing.
  //   3.  A removal with the right id works once.
  //   4.  The other name of the module stays until the module ends.
  uint32_t Ends = 0;
  Runtime::StoreManager Store;
  auto *const Mod = makeCounted(Ends);

  // 1. Two registrations have different ids that are not 0.
  const auto First = Store.addRegistration(Mod, "a"sv);
  const auto Second = Store.addRegistration(Mod, "b"sv);
  ASSERT_TRUE(First);
  ASSERT_TRUE(Second);
  EXPECT_NE(*First, 0U);
  EXPECT_NE(*Second, 0U);
  EXPECT_NE(*First, *Second);

  // 2. A removal with a wrong id removes nothing.
  EXPECT_FALSE(Store.removeRegistration("a"sv, *Second));
  EXPECT_FALSE(Store.removeRegistration("a"sv, 0));
  EXPECT_FALSE(Store.removeRegistration("c"sv, *First));
  EXPECT_EQ(Store.findModule("a"sv), Mod);
  EXPECT_EQ(Store.findModule("b"sv), Mod);

  // 3. A removal with the right id works once.
  EXPECT_TRUE(Store.removeRegistration("a"sv, *First));
  EXPECT_FALSE(Store.removeRegistration("a"sv, *First));
  EXPECT_EQ(Store.findModule("a"sv), nullptr);

  // 4. The other name of the module stays until the module ends.
  EXPECT_EQ(Store.findModule("b"sv), Mod);
  Mod->terminate();
  EXPECT_EQ(Ends, 1U);
  EXPECT_EQ(Store.getModuleListSize(), 0U);
}

TEST(StoreManagerTest, StaleIdKeepsReplacement) {
  // Test an old registration whose name has a new owner.
  //
  //   1.  The end of the old module keeps the new entry.
  //   2.  A removal with the old id keeps the new entry.
  uint32_t Ends = 0;
  Runtime::Instance::ModuleInstance New("new");
  Runtime::StoreManager Store;
  auto *const Old = makeCounted(Ends);
  const auto Id = Store.addRegistration(Old, "n"sv);
  ASSERT_TRUE(Id);
  ASSERT_TRUE(Store.unregisterModule("n"sv));
  ASSERT_TRUE(Store.registerModule(&New, "n"sv));

  // 1. The end of the old module keeps the new entry.
  Old->terminate();
  EXPECT_EQ(Ends, 1U);
  EXPECT_EQ(Store.findModule("n"sv), &New);

  // 2. A removal with the old id keeps the new entry.
  EXPECT_FALSE(Store.removeRegistration("n"sv, *Id));
  EXPECT_EQ(Store.findModule("n"sv), &New);
}

TEST(StoreManagerTest, ReleaseRacesReplacement) {
  // Test the end of a module against the replacement of its entry. This is a
  // best-effort race.
  //
  //   1.  The name has the new module after both.
  constexpr uint32_t Rounds = 2000;
  uint32_t Ends = 0;
  for (uint32_t Round = 0; Round < Rounds; ++Round) {
    Runtime::Instance::ModuleInstance New("new");
    Runtime::StoreManager Store;
    auto *const Old = makeCounted(Ends);
    ASSERT_TRUE(Store.registerModule(Old, "n"sv));
    Expect<void> Res;
    race([&]() { Old->terminate(); },
         [&]() {
           // The release can remove the entry first.
           static_cast<void>(Store.unregisterModule("n"sv));
           Res = Store.registerModule(&New, "n"sv);
         });
    // 1. The name has the new module after both.
    ASSERT_TRUE(Res);
    ASSERT_EQ(Store.findModule("n"sv), &New);
  }
  EXPECT_EQ(Ends, Rounds);
}

TEST(StoreManagerTest, StoreEndRacesRelease) {
  // Test the end and the reset of a store against the end of a module that it
  // lists. This is a best-effort race.
  //
  //   1.  The store ends.
  //   2.  The store is reset, and a new module takes the name.
  constexpr uint32_t Rounds = 2000;

  // 1. The store ends.
  {
    uint32_t Ends = 0;
    for (uint32_t Round = 0; Round < Rounds; ++Round) {
      auto Store = std::make_unique<Runtime::StoreManager>();
      auto *const Mod = makeCounted(Ends);
      ASSERT_TRUE(Store->registerModule(Mod, "a"sv));
      ASSERT_TRUE(Store->registerModule(Mod, "b"sv));
      race([&]() { Mod->terminate(); }, [&]() { Store.reset(); });
    }
    EXPECT_EQ(Ends, Rounds);
  }

  // 2. The store is reset, and a new module takes the name.
  {
    uint32_t Ends = 0;
    for (uint32_t Round = 0; Round < Rounds; ++Round) {
      Runtime::Instance::ModuleInstance New("new");
      Runtime::StoreManager Store;
      auto *const Old = makeCounted(Ends);
      ASSERT_TRUE(Store.registerModule(Old, "n"sv));
      Expect<void> Res;
      race([&]() { Old->terminate(); },
           [&]() {
             Store.reset();
             Res = Store.registerModule(&New, "n"sv);
           });
      ASSERT_TRUE(Res);
      ASSERT_EQ(Store.findModule("n"sv), &New);
      EXPECT_EQ(Store.getModuleListSize(), 1U);
    }
    EXPECT_EQ(Ends, Rounds);
  }
}

} // namespace
