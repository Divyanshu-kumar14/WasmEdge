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
/// lifetime word and the node table.
///
//===----------------------------------------------------------------------===//

#include "gc/lifetimeword.h"
#include "gc/nodetable.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <set>

namespace {

using namespace WasmEdge;
using GC::OwnerRelease;
using GC::PinKind;

struct TestEntry {
  uint32_t Index;
  std::atomic<uint32_t> Generation;
  TestEntry *NextFree;
};

// Takes an entry, and grows the table first if it has no room.
template <typename TableT> TestEntry *growAndTake(TableT &Table) {
  if (auto *Entry = Table.takeLocked()) {
    return Entry;
  }
  auto Growth = Table.makeGrowth();
  if (!Growth) {
    return nullptr;
  }
  Table.growLocked(*Growth);
  return Table.takeLocked();
}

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

TEST(GCModuleNodeTest, TableReusesEntries) {
  // Test the reuse of entries.
  //   1.  The first entry has index 1 and generation 1.
  //   2.  A freed entry comes back with a new generation.
  //   3.  Growth keeps the indexes distinct and moves no entry.
  using Id = GC::NodeId<32, 32>;
  using Table = GC::NodeTable<TestEntry, Id>;
  static_assert(Table::kChunkEntries == 4096);
  Table T;

  // 1. The first entry has index 1 and generation 1.
  EXPECT_EQ(T.takeLocked(), nullptr);
  EXPECT_FALSE(T.isFullLocked());
  EXPECT_EQ(T.find(Id{}), nullptr);
  TestEntry *First = growAndTake(T);
  ASSERT_NE(First, nullptr);
  EXPECT_EQ(First->Index, 1U);
  EXPECT_EQ(First->Generation.load(), 1U);
  EXPECT_EQ(T.get(1), First);
  EXPECT_EQ(T.find(Id{1, 1}), First);
  EXPECT_EQ(T.find(Id{1, 0}), nullptr);
  EXPECT_EQ(T.find(Id{1, 2}), nullptr);

  // 2. After a free, the old id finds nothing, and the entry comes back.
  T.freeLocked(*First);
  EXPECT_EQ(T.find(Id{1, 1}), nullptr);
  EXPECT_EQ(T.takeLocked(), First);
  EXPECT_EQ(First->Index, 1U);
  EXPECT_EQ(First->Generation.load(), 2U);
  EXPECT_EQ(T.find(Id{1, 2}), First);
  EXPECT_EQ(T.find(Id{1, 1}), nullptr);

  // 3. After 5,000 takes, the indexes are distinct and no entry moved.
  std::set<uint32_t> Indexes{First->Index};
  for (uint32_t I = 0; I < 5000; ++I) {
    TestEntry *Entry = growAndTake(T);
    ASSERT_NE(Entry, nullptr);
    EXPECT_EQ(T.get(Entry->Index), Entry);
    Indexes.insert(Entry->Index);
  }
  EXPECT_EQ(Indexes.size(), 5001U);
  EXPECT_EQ(Indexes.count(0), 0U);
  EXPECT_EQ(T.get(1), First);
}

TEST(GCModuleNodeTest, TableRetiresEntries) {
  // Test the limits of the table.
  //   1.  A table with no index left is full.
  //   2.  An entry at the last generation is retired.
  using Id = GC::NodeId<3, 2>;
  using Table = GC::NodeTable<TestEntry, Id>;
  static_assert(Table::kChunkEntries == 8);
  static_assert(Id::kMaxGeneration == 3);
  Table T;

  // 1. Seven takes pass, and then the table is full.
  TestEntry *First = nullptr;
  for (uint32_t I = 1; I <= 7; ++I) {
    TestEntry *Entry = growAndTake(T);
    ASSERT_NE(Entry, nullptr);
    EXPECT_EQ(Entry->Index, I);
    EXPECT_FALSE(I < 7 && T.isFullLocked());
    if (I == 1) {
      First = Entry;
    }
  }
  EXPECT_EQ(T.takeLocked(), nullptr);
  EXPECT_TRUE(T.isFullLocked());

  // 2. One entry goes through generations 1, 2, and 3.
  for (uint32_t Generation = 1; Generation <= 3; ++Generation) {
    EXPECT_EQ(First->Generation.load(), Generation);
    EXPECT_EQ(T.find(Id{1, Generation}), First);
    T.freeLocked(*First);
    if (Generation < 3) {
      EXPECT_FALSE(T.isFullLocked());
      ASSERT_EQ(T.takeLocked(), First);
    }
  }
  EXPECT_EQ(First->Generation.load(), 0U);
  EXPECT_EQ(T.takeLocked(), nullptr);
  EXPECT_TRUE(T.isFullLocked());
  for (uint32_t Generation = 0; Generation <= 3; ++Generation) {
    EXPECT_EQ(T.find(Id{1, Generation}), nullptr);
  }
}

TEST(GCModuleNodeTest, TableDropsUnusedGrowth) {
  // Test a growth that the table does not need.
  //   1.  The second of two growths changes nothing.
  using Id = GC::NodeId<3, 2>;
  GC::NodeTable<TestEntry, Id> T;

  // 1. The second of two growths changes nothing.
  auto Used = T.makeGrowth();
  auto Unused = T.makeGrowth();
  ASSERT_TRUE(Used);
  ASSERT_TRUE(Unused);
  T.growLocked(*Used);
  TestEntry *First = T.takeLocked();
  TestEntry *Second = T.takeLocked();
  ASSERT_NE(First, nullptr);
  ASSERT_NE(Second, nullptr);
  T.growLocked(*Unused);
  EXPECT_EQ(T.get(1), First);
  EXPECT_EQ(T.get(2), Second);
  EXPECT_EQ(T.find(Id{1, 1}), First);
  EXPECT_EQ(T.find(Id{2, 1}), Second);
  for (uint32_t I = 3; I <= 7; ++I) {
    TestEntry *Entry = T.takeLocked();
    ASSERT_NE(Entry, nullptr);
    EXPECT_EQ(Entry->Index, I);
  }
  EXPECT_EQ(T.takeLocked(), nullptr);
  EXPECT_TRUE(T.isFullLocked());
}

} // namespace
