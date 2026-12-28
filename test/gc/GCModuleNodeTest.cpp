// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/test/gc/GCModuleNodeTest.cpp - Module node tests ---------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains tests for the module nodes of the collector: the
/// lifetime word.
///
//===----------------------------------------------------------------------===//

#include "gc/lifetimeword.h"

#include <gtest/gtest.h>

namespace {

using namespace WasmEdge;
using GC::OwnerRelease;
using GC::PinKind;

TEST(GCModuleNodeTest, WordCountsPins) {
  // Test the pin counts of the lifetime word.
  //   1.  A new word has only the owner.
  //   2.  Import and async pins count apart.
  //   3.  A full count refuses a pin and changes nothing.

  // 1. A new word has only the owner.
  {
    GC::LifetimeWord<> Word;
    const auto S = Word.load();
    EXPECT_TRUE(S.Owner);
    EXPECT_FALSE(S.Escaped);
    EXPECT_FALSE(S.Pending);
    EXPECT_FALSE(S.Closing);
    EXPECT_EQ(S.ImportPins, 0U);
    EXPECT_EQ(S.AsyncPins, 0U);
    EXPECT_FALSE(S.hasPins());
  }

  // 2. Import and async pins count apart.
  {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    auto S = Word.load();
    EXPECT_EQ(S.ImportPins, 2U);
    EXPECT_EQ(S.AsyncPins, 1U);
    EXPECT_TRUE(S.hasPins());

    EXPECT_TRUE(Word.tryRelease(PinKind::Import));
    S = Word.load();
    EXPECT_EQ(S.ImportPins, 1U);
    EXPECT_EQ(S.AsyncPins, 1U);
    EXPECT_TRUE(S.Owner);
  }

  // 3. A full count refuses a pin and changes nothing.
  for (const auto Kind : {PinKind::Import, PinKind::Async}) {
    GC::LifetimeWord<3> Word;
    static_assert(GC::LifetimeWord<3>::kMaxPins == 7);
    for (uint32_t I = 0; I < 7; ++I) {
      EXPECT_TRUE(Word.tryAdd(Kind));
    }
    const auto Before = Word.load();
    EXPECT_FALSE(Word.tryAdd(Kind));
    const auto After = Word.load();
    EXPECT_EQ(After.Owner, Before.Owner);
    EXPECT_EQ(After.Escaped, Before.Escaped);
    EXPECT_EQ(After.Pending, Before.Pending);
    EXPECT_EQ(After.Closing, Before.Closing);
    EXPECT_EQ(After.ImportPins, Before.ImportPins);
    EXPECT_EQ(After.AsyncPins, Before.AsyncPins);

    const auto Other =
        Kind == PinKind::Import ? PinKind::Async : PinKind::Import;
    EXPECT_TRUE(Word.tryAdd(Other));
    const auto S = Word.load();
    EXPECT_EQ(S.ImportPins, Kind == PinKind::Import ? 7U : 1U);
    EXPECT_EQ(S.AsyncPins, Kind == PinKind::Async ? 7U : 1U);
  }
}

TEST(GCModuleNodeTest, WordReleasesOwner) {
  // Test the release of the owner.
  //   1.  With no pin, the owner deletes now.
  //   2.  A second release is repeated.
  //   3.  A pin of either kind makes the release pending.
  //   4.  An escaped module is pending with no pin.

  // 1. With no pin, the owner deletes now. 2. A second release is repeated.
  {
    GC::LifetimeWord<> Word;
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::DeleteNow);
    auto S = Word.load();
    EXPECT_FALSE(S.Owner);
    EXPECT_FALSE(S.Pending);
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Repeated);
    S = Word.load();
    EXPECT_FALSE(S.Owner);
    EXPECT_FALSE(S.Pending);
  }

  // 3. A pin of either kind makes the release pending.
  for (const auto Kind : {PinKind::Import, PinKind::Async}) {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(Kind));
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    const auto S = Word.load();
    EXPECT_FALSE(S.Owner);
    EXPECT_TRUE(S.Pending);
    EXPECT_TRUE(S.hasPins());
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Repeated);
  }

  // 4. An escaped module is pending with no pin.
  {
    GC::LifetimeWord<> Word;
    Word.setEscaped();
    Word.setEscaped();
    EXPECT_TRUE(Word.load().Escaped);
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    const auto S = Word.load();
    EXPECT_FALSE(S.Owner);
    EXPECT_TRUE(S.Escaped);
    EXPECT_TRUE(S.Pending);
  }
}

TEST(GCModuleNodeTest, WordReleasesPins) {
  // Test the release of pins.
  //   1.  With an owner, the fast path takes the last pin.
  //   2.  When pending, the fast path leaves the last pin.
  //   3.  The slow path reports the delete only when it takes the last pin.
  //   4.  The slow path reports no delete for an escaped module.

  // 1. With an owner, the fast path takes the last pin.
  for (const auto Kind : {PinKind::Import, PinKind::Async}) {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(Kind));
    EXPECT_TRUE(Word.tryRelease(Kind));
    const auto S = Word.load();
    EXPECT_TRUE(S.Owner);
    EXPECT_FALSE(S.hasPins());
  }

  // 2. When pending, the fast path leaves the last pin. 3. The slow path takes
  // it and reports the delete.
  for (const auto Last : {PinKind::Import, PinKind::Async}) {
    const auto First =
        Last == PinKind::Import ? PinKind::Async : PinKind::Import;
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    EXPECT_TRUE(Word.tryRelease(First));
    const auto Before = Word.load();
    EXPECT_FALSE(Word.tryRelease(Last));
    const auto After = Word.load();
    EXPECT_EQ(After.Pending, Before.Pending);
    EXPECT_EQ(After.ImportPins, Before.ImportPins);
    EXPECT_EQ(After.AsyncPins, Before.AsyncPins);
    EXPECT_TRUE(After.hasPins());

    EXPECT_TRUE(Word.releaseSlow(Last));
    const auto S = Word.load();
    EXPECT_TRUE(S.Pending);
    EXPECT_FALSE(S.hasPins());
  }

  // 3. The slow path reports no delete while a pin is left.
  {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    EXPECT_FALSE(Word.releaseSlow(PinKind::Import));
    EXPECT_EQ(Word.load().AsyncPins, 1U);
  }

  // 4. The slow path reports no delete for an escaped module.
  {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    Word.setEscaped();
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    EXPECT_TRUE(Word.tryRelease(PinKind::Import));
    EXPECT_FALSE(Word.tryRelease(PinKind::Async));
    EXPECT_FALSE(Word.releaseSlow(PinKind::Async));
    const auto S = Word.load();
    EXPECT_TRUE(S.Escaped);
    EXPECT_FALSE(S.hasPins());
  }
}

} // namespace
