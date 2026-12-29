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
/// lifetime word, the node table, and the module graph.
///
//===----------------------------------------------------------------------===//

#include "gc/lifetimeword.h"
#include "gc/modulegraph.h"
#include "gc/nodetable.h"

// GCHostRootsTest.cpp has the operators of the binary.
#define WASMEDGE_TEST_ALLOC_FAIL_NO_OPERATORS
#include "../common/allocfail.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <vector>

namespace {

using namespace WasmEdge;
using GC::NodeState;
using GC::OwnerRelease;
using GC::PinKind;
using Graph = GC::ModuleGraph<2, GC::NodeId<4, 3>>;
using WideGraph = GC::ModuleGraph<30, GC::NodeId<32, 32>>;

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

template <typename SnapshotT>
void expectSame(const SnapshotT &A, const SnapshotT &B) {
  EXPECT_EQ(A.Owner, B.Owner);
  EXPECT_EQ(A.Escaped, B.Escaped);
  EXPECT_EQ(A.Pending, B.Pending);
  EXPECT_EQ(A.Closing, B.Closing);
  EXPECT_EQ(A.ImportPins, B.ImportPins);
  EXPECT_EQ(A.AsyncPins, B.AsyncPins);
}

// Creates a node with no module.
template <typename GraphT> typename GraphT::Node *makeNode(GraphT &G) {
  auto Res = G.createNode(nullptr);
  EXPECT_TRUE(Res);
  return Res ? *Res : nullptr;
}

// Adds an edge from `Importer` to each of `Providers`.
template <typename GraphT>
void link(GraphT &G, typename GraphT::Node &Importer,
          std::initializer_list<typename GraphT::Node *> Providers) {
  ASSERT_TRUE(
      G.reserveEdges(Importer, static_cast<uint32_t>(Providers.size())));
  for (auto *Provider : Providers) {
    EXPECT_TRUE(G.addEdge(Importer, *Provider));
  }
}

// Ends `First` and each node that this lets go. Returns their indexes in order.
template <typename GraphT>
std::vector<uint32_t> endNode(GraphT &G, typename GraphT::Node &First) {
  std::vector<uint32_t> Indexes;
  typename GraphT::Node *Ended = nullptr;
  for (auto *N = &First; N != nullptr;) {
    Indexes.push_back(N->Index);
    G.beginDelete(*N);
    G.endModule(*N, Ended);
    G.endDelete(*N);
    N = Ended;
    if (N != nullptr) {
      Ended = N->NextEnded;
    }
  }
  return Indexes;
}

// Runs `Setup`, then `A` and `B` on two threads at about the same time, then
// `Verify`, in each round. The threads swap `A` and `B` after each round. Ends
// early after a failure.
template <typename SetupT, typename AT, typename BT, typename VerifyT>
void runRace(uint32_t Rounds, SetupT &&Setup, AT &&A, BT &&B,
             VerifyT &&Verify) {
  std::atomic<uint32_t> Started{0}, Arrived{0}, Finished{0};
  std::atomic<bool> Stop{false};
  const auto Run = [&](uint32_t Round, bool First) {
    Arrived.fetch_add(1);
    for (uint32_t Spins = 0; Arrived.load() < 2 * Round; ++Spins) {
      if (Spins > 1000) {
        std::this_thread::yield();
      }
    }
    if (First) {
      A();
    } else {
      B();
    }
  };
  std::thread Other([&]() {
    for (uint32_t Round = 1;; ++Round) {
      while (Started.load() != Round) {
        if (Stop.load()) {
          return;
        }
        std::this_thread::yield();
      }
      Run(Round, Round % 2 == 0);
      Finished.store(Round);
    }
  });
  for (uint32_t Round = 1; Round <= Rounds; ++Round) {
    Setup();
    if (testing::Test::HasFailure()) {
      break;
    }
    Started.store(Round);
    Run(Round, Round % 2 != 0);
    while (Finished.load() != Round) {
      std::this_thread::yield();
    }
    Verify();
  }
  Stop.store(true);
  Other.join();
}

TEST(GCModuleNodeTest, WordCountsPins) {
  // Test the pin counts of the lifetime word.
  //
  //   1.  A new word has only the owner.
  //   2.  Import and async pins count apart.
  //   3.  A full count refuses a pin and changes nothing.
  //   4.  A reset gives the content of a new word.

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

  // 4. A reset gives the content of a new word.
  {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    Word.setEscaped();
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    Word.reset();
    expectSame(Word.load(), GC::LifetimeWord<>().load());
  }
}

TEST(GCModuleNodeTest, WordReleasesOwner) {
  // Test the release of the owner.
  //
  //   1.  With no pin, the owner deletes now.
  //   2.  A second release is repeated.
  //   3.  A pin of either kind makes the release pending.
  //   4.  An escaped module is pending with no pin.
  //   5.  `setClosing` sets only the closing flag, which stays set.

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

  // 5. `setClosing` sets only the closing flag, which stays set.
  {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    Word.setEscaped();
    auto Expected = Word.load();
    Expected.Closing = true;
    Word.setClosing();
    expectSame(Word.load(), Expected);
    Word.setClosing();
    expectSame(Word.load(), Expected);
  }
}

TEST(GCModuleNodeTest, WordReleasesPins) {
  // Test the release of pins.
  //
  //   1.  With an owner, the fast path takes the last pin.
  //   2.  When pending, the fast path leaves the last pin.
  //   3.  The slow path takes the last pin and reports the delete.
  //   4.  The slow path reports no delete while a pin is left.
  //   5.  The slow path reports no delete for an escaped module.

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

  // 4. The slow path reports no delete while a pin is left.
  {
    GC::LifetimeWord<> Word;
    EXPECT_TRUE(Word.tryAdd(PinKind::Import));
    EXPECT_TRUE(Word.tryAdd(PinKind::Async));
    EXPECT_EQ(Word.releaseOwner(), OwnerRelease::Pending);
    EXPECT_FALSE(Word.releaseSlow(PinKind::Import));
    EXPECT_EQ(Word.load().AsyncPins, 1U);
  }

  // 5. The slow path reports no delete for an escaped module.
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
  //
  //   1.  The first entry has index 1 and generation 1.
  //   2.  A freed entry comes back with a new generation.
  //   3.  Growth keeps the indexes distinct and moves no entry.
  //   4.  Index 0 names no entry.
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

  // 4. Index 0 names no entry, also with the generation of its chunk.
  EXPECT_EQ(T.get(0)->Generation.load(), 1U);
  EXPECT_EQ(T.find(Id{0, 1}), nullptr);
}

TEST(GCModuleNodeTest, TableAppendsChunks) {
  // Test growths that find chunks in the table.
  //
  //   1.  Two growths made for an empty table append two chunks.
  //   2.  Two growths made after the directory exists append two chunks.

  // 1. Two growths made for an empty table append two chunks.
  {
    using Id = GC::NodeId<13, 2>;
    using Table = GC::NodeTable<TestEntry, Id>;
    static_assert(Table::kChunkEntries == 4096);
    Table T;
    auto First = T.makeGrowth();
    auto Second = T.makeGrowth();
    ASSERT_TRUE(First);
    ASSERT_TRUE(Second);
    T.growLocked(*First);
    T.growLocked(*Second);
    for (uint32_t I = 1; I < 2 * 4096; ++I) {
      TestEntry *Entry = T.takeLocked();
      ASSERT_NE(Entry, nullptr);
      ASSERT_EQ(Entry->Index, I);
      ASSERT_EQ(T.find(Id{I, 1}), Entry);
    }
    EXPECT_EQ(T.takeLocked(), nullptr);
    EXPECT_TRUE(T.isFullLocked());
  }

  // 2. Two growths made after the directory exists append two chunks.
  {
    using Id = GC::NodeId<14, 2>;
    GC::NodeTable<TestEntry, Id> T;
    ASSERT_NE(growAndTake(T), nullptr);
    auto Second = T.makeGrowth();
    auto Third = T.makeGrowth();
    ASSERT_TRUE(Second);
    ASSERT_TRUE(Third);
    T.growLocked(*Second);
    T.growLocked(*Third);
    for (uint32_t I = 2; I < 3 * 4096; ++I) {
      TestEntry *Entry = T.takeLocked();
      ASSERT_NE(Entry, nullptr);
      ASSERT_EQ(Entry->Index, I);
      ASSERT_EQ(T.find(Id{I, 1}), Entry);
    }
    EXPECT_EQ(T.takeLocked(), nullptr);
    EXPECT_FALSE(T.isFullLocked());
  }
}

TEST(GCModuleNodeTest, TableRetiresEntries) {
  // Test the limits of the table.
  //
  //   1.  A table with no index left is full.
  //   2.  An entry at the last generation is retired.
  //   3.  A debug build refuses to free a retired entry.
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

  // 3. A debug build refuses to free a retired entry.
#if !defined(NDEBUG) && GTEST_HAS_DEATH_TEST
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(T.freeLocked(*First), "");
#endif
}

TEST(GCModuleNodeTest, TableDropsUnusedGrowth) {
  // Test a growth that the table does not need.
  //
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

TEST(GCModuleNodeTest, EdgesPinOnce) {
  // Test the edges and the pins that they hold.
  //
  //   1.  Two edges to one provider are one edge with one pin.
  //   2.  More room keeps the edges.
  //   3.  In a diamond, the end of an importer lowers each count by one.
  //   4.  The end of a chain ends each released provider once.

  // 1. Two edges to one provider are one edge with one pin.
  {
    Graph G;
    auto *Importer = makeNode(G);
    auto *Provider = makeNode(G);
    ASSERT_TRUE(Importer != nullptr && Provider != nullptr);
    link(G, *Importer, {Provider, Provider});
    EXPECT_EQ(Importer->Providers, std::vector<Graph::Node *>{Provider});
    EXPECT_EQ(Provider->Word.load().ImportPins, 1U);

    // 2. More room keeps the edges.
    const auto *Room = Importer->Providers.data();
    EXPECT_TRUE(G.reserveEdges(*Importer, 1));
    EXPECT_EQ(Importer->Providers.data(), Room);
    EXPECT_TRUE(G.reserveEdges(*Importer, 100));
    EXPECT_GE(Importer->Providers.capacity(), 101U);
    EXPECT_EQ(Importer->Providers, std::vector<Graph::Node *>{Provider});
    EXPECT_EQ(Provider->Word.load().ImportPins, 1U);
  }

  // 3. In a diamond, the end of an importer lowers each count by one.
  {
    Graph G;
    auto *Top = makeNode(G);
    auto *Left = makeNode(G);
    auto *Right = makeNode(G);
    auto *Bottom = makeNode(G);
    ASSERT_TRUE(Top != nullptr && Left != nullptr && Right != nullptr &&
                Bottom != nullptr);
    link(G, *Left, {Bottom});
    link(G, *Right, {Bottom});
    link(G, *Top, {Left, Right});
    EXPECT_EQ(Left->Word.load().ImportPins, 1U);
    EXPECT_EQ(Right->Word.load().ImportPins, 1U);
    EXPECT_EQ(Bottom->Word.load().ImportPins, 2U);

    EXPECT_EQ(endNode(G, *Top).size(), 1U);
    EXPECT_EQ(Left->Word.load().ImportPins, 0U);
    EXPECT_EQ(Right->Word.load().ImportPins, 0U);
    EXPECT_EQ(Bottom->Word.load().ImportPins, 2U);
    EXPECT_EQ(endNode(G, *Left).size(), 1U);
    EXPECT_EQ(Bottom->Word.load().ImportPins, 1U);
    EXPECT_EQ(endNode(G, *Right).size(), 1U);
    EXPECT_EQ(Bottom->Word.load().ImportPins, 0U);
    EXPECT_EQ(Bottom->State.load(), NodeState::Live);
    EXPECT_EQ(G.getNodeCount(), 1U);
  }

  // 4. The end of a chain ends each released provider once.
  {
    Graph G;
    auto *Importer = makeNode(G);
    auto *Middle = makeNode(G);
    auto *Last = makeNode(G);
    ASSERT_TRUE(Importer != nullptr && Middle != nullptr && Last != nullptr);
    link(G, *Middle, {Last});
    link(G, *Importer, {Middle});
    const std::vector<uint32_t> Expected{Importer->Index, Middle->Index,
                                         Last->Index};
    EXPECT_FALSE(G.releaseOwner(*Last));
    EXPECT_FALSE(G.releaseOwner(*Middle));
    EXPECT_EQ(G.getPendingCount(), 2U);
    ASSERT_TRUE(G.releaseOwner(*Importer));
    EXPECT_EQ(endNode(G, *Importer), Expected);
    EXPECT_EQ(G.getPendingCount(), 0U);
    EXPECT_EQ(G.getNodeCount(), 0U);
  }
}

TEST(GCModuleNodeTest, AdmissionFailureChangesNothing) {
  // Test the failures of an admission.
  //
  //   1.  A provider with a full count refuses an edge.
  //   2.  A pending provider refuses an edge.
  //   3.  A module with a full count refuses a holder.
  //   4.  A full table refuses a node.
  Graph G;
  auto *Importer = makeNode(G);
  auto *Provider = makeNode(G);
  ASSERT_TRUE(Importer != nullptr && Provider != nullptr);
  ASSERT_TRUE(G.reserveEdges(*Importer, 1));
  for (uint32_t I = 0; I < 3; ++I) {
    EXPECT_TRUE(G.addHolder(*Provider));
  }

  // 1. A provider with a full count refuses an edge.
  {
    const auto Before = Provider->Word.load();
    EXPECT_EQ(Before.ImportPins, 3U);
    const auto Res = G.addEdge(*Importer, *Provider);
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), ErrCode::Value::ModulePinLimit);
    EXPECT_TRUE(Importer->Providers.empty());
    expectSame(Provider->Word.load(), Before);
  }

  // 2. A pending provider refuses an edge, also with room for a pin.
  {
    EXPECT_FALSE(G.releaseOwner(*Provider));
    EXPECT_FALSE(G.releaseDependent(*Provider));
    const auto Before = Provider->Word.load();
    EXPECT_EQ(Before.ImportPins, 2U);
    const auto Res = G.addEdge(*Importer, *Provider);
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), ErrCode::Value::ModuleReleased);
    EXPECT_TRUE(Importer->Providers.empty());
    expectSame(Provider->Word.load(), Before);
    EXPECT_EQ(Provider->State.load(), NodeState::Pending);
  }

  // 3. A pending module takes a holder until its count is full.
  {
    EXPECT_TRUE(G.addHolder(*Provider));
    const auto Before = Provider->Word.load();
    EXPECT_EQ(Before.ImportPins, 3U);
    const auto Res = G.addHolder(*Provider);
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), ErrCode::Value::ModulePinLimit);
    expectSame(Provider->Word.load(), Before);
  }

  // 4. A full table refuses a node.
  {
    for (uint32_t I = 3; I <= 15; ++I) {
      ASSERT_NE(makeNode(G), nullptr);
    }
    EXPECT_EQ(G.getNodeCount(), 15U);
    const auto Res = G.createNode(nullptr);
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), ErrCode::Value::AllocationFailed);
    EXPECT_EQ(G.getNodeCount(), 15U);
    EXPECT_EQ(G.getPendingCount(), 1U);
  }
}

TEST(GCModuleNodeTest, ReleaseStates) {
  // Test the states after the releases of the owner and a holder.
  //
  //   1.  With no pin, the owner release queues the delete.
  //   2.  With a holder, the last pin queues the delete.
  //   3.  Modules leave the pending list in any order.
  //   4.  An escaped module stays pending.
  Graph G;

  // 1. With no pin, the owner release queues the delete.
  {
    auto *N = makeNode(G);
    ASSERT_NE(N, nullptr);
    EXPECT_TRUE(G.releaseOwner(*N));
    EXPECT_EQ(N->State.load(), NodeState::DeletingQueued);
    EXPECT_EQ(G.getPendingCount(), 0U);
    EXPECT_FALSE(G.releaseOwner(*N));
    EXPECT_EQ(N->State.load(), NodeState::DeletingQueued);
    EXPECT_EQ(endNode(G, *N).size(), 1U);
  }

  // 2. With a holder, the last pin queues the delete.
  {
    auto *N = makeNode(G);
    ASSERT_NE(N, nullptr);
    EXPECT_TRUE(G.addHolder(*N));
    EXPECT_FALSE(G.releaseOwner(*N));
    EXPECT_EQ(N->State.load(), NodeState::Pending);
    EXPECT_EQ(G.getPendingCount(), 1U);
    EXPECT_FALSE(G.releaseOwner(*N));
    EXPECT_EQ(G.getPendingCount(), 1U);
    EXPECT_TRUE(G.releaseDependent(*N));
    EXPECT_EQ(N->State.load(), NodeState::DeletingQueued);
    EXPECT_EQ(G.getPendingCount(), 0U);
    EXPECT_EQ(endNode(G, *N).size(), 1U);
  }
  EXPECT_EQ(G.getNodeCount(), 0U);

  // 3. Modules leave the pending list in any order.
  {
    std::vector<Graph::Node *> Nodes;
    for (uint32_t I = 0; I < 3; ++I) {
      Nodes.push_back(makeNode(G));
      ASSERT_NE(Nodes.back(), nullptr);
      EXPECT_TRUE(G.addHolder(*Nodes.back()));
      EXPECT_FALSE(G.releaseOwner(*Nodes.back()));
    }
    EXPECT_EQ(G.getPendingCount(), 3U);
    uint64_t Left = 3;
    for (const uint32_t I : {1U, 0U, 2U}) {
      EXPECT_TRUE(G.releaseDependent(*Nodes[I]));
      EXPECT_EQ(G.getPendingCount(), --Left);
      EXPECT_EQ(endNode(G, *Nodes[I]).size(), 1U);
    }
  }
  EXPECT_EQ(G.getNodeCount(), 0U);

  // 4. An escaped module stays pending. The graph frees its node.
  {
    auto *N = makeNode(G);
    ASSERT_NE(N, nullptr);
    EXPECT_TRUE(G.addHolder(*N));
    N->Word.setEscaped();
    EXPECT_FALSE(G.releaseOwner(*N));
    EXPECT_FALSE(G.releaseDependent(*N));
    EXPECT_FALSE(N->Word.load().hasPins());
    EXPECT_EQ(N->State.load(), NodeState::Pending);
    EXPECT_EQ(G.getPendingCount(), 1U);
    EXPECT_EQ(G.getNodeCount(), 1U);
  }
}

TEST(GCModuleNodeTest, AsyncPins) {
  // Test the async pins of a module.
  //
  //   1.  With an async pin, the owner release makes the module pending.
  //   2.  The release of the last async pin leaves the module pending.
  //   3.  A pending module refuses an async pin.
  //   4.  A full count refuses an async pin and changes nothing.
  //   5.  With both kinds, the import pin goes first. Nothing ends the module.
  //   6.  With both kinds, the async pin goes first. The import pin ends the
  //       module.
  Graph G;

  // 1. With an async pin, the owner release makes the module pending.
  auto *N = makeNode(G);
  ASSERT_NE(N, nullptr);
  EXPECT_TRUE(G.addAsyncPin(*N));
  EXPECT_TRUE(G.addAsyncPin(*N));
  EXPECT_EQ(N->Word.load().AsyncPins, 2U);
  EXPECT_EQ(N->Word.load().ImportPins, 0U);
  G.releaseAsyncPin(*N);
  EXPECT_EQ(N->Word.load().AsyncPins, 1U);
  EXPECT_FALSE(G.releaseOwner(*N));
  EXPECT_EQ(N->State.load(), NodeState::Pending);
  EXPECT_EQ(G.getPendingCount(), 1U);

  // 2. The release of the last async pin leaves the module pending.
  G.releaseAsyncPin(*N);
  EXPECT_FALSE(N->Word.load().hasPins());
  EXPECT_EQ(N->State.load(), NodeState::Pending);
  EXPECT_EQ(G.getPendingCount(), 1U);
  EXPECT_EQ(G.getNodeCount(), 1U);

  // 3. A pending module refuses an async pin.
  {
    const auto Before = N->Word.load();
    const auto Res = G.addAsyncPin(*N);
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), ErrCode::Value::ModuleReleased);
    expectSame(N->Word.load(), Before);
  }

  // 4. A full count refuses an async pin and changes nothing.
  {
    auto *Full = makeNode(G);
    ASSERT_NE(Full, nullptr);
    for (uint32_t I = 0; I < 3; ++I) {
      EXPECT_TRUE(G.addAsyncPin(*Full));
    }
    const auto Before = Full->Word.load();
    const auto Res = G.addAsyncPin(*Full);
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), ErrCode::Value::ModulePinLimit);
    expectSame(Full->Word.load(), Before);
    EXPECT_EQ(Full->State.load(), NodeState::Live);
    for (uint32_t I = 0; I < 3; ++I) {
      G.releaseAsyncPin(*Full);
    }
    EXPECT_TRUE(G.releaseOwner(*Full));
    EXPECT_EQ(endNode(G, *Full).size(), 1U);
  }

  // 5. With both kinds, the import pin goes first. Nothing ends the module.
  {
    auto *Both = makeNode(G);
    ASSERT_NE(Both, nullptr);
    EXPECT_TRUE(G.addHolder(*Both));
    EXPECT_TRUE(G.addAsyncPin(*Both));
    EXPECT_FALSE(G.releaseOwner(*Both));
    EXPECT_FALSE(G.releaseDependent(*Both));
    G.releaseAsyncPin(*Both);
    EXPECT_FALSE(Both->Word.load().hasPins());
    EXPECT_EQ(Both->State.load(), NodeState::Pending);
    EXPECT_EQ(G.getPendingCount(), 2U);
  }

  // 6. With both kinds, the async pin goes first. The import pin ends the
  // module.
  {
    auto *Both = makeNode(G);
    ASSERT_NE(Both, nullptr);
    EXPECT_TRUE(G.addHolder(*Both));
    EXPECT_TRUE(G.addAsyncPin(*Both));
    EXPECT_FALSE(G.releaseOwner(*Both));
    G.releaseAsyncPin(*Both);
    EXPECT_EQ(Both->State.load(), NodeState::Pending);
    EXPECT_EQ(G.getPendingCount(), 3U);
    EXPECT_TRUE(G.releaseDependent(*Both));
    EXPECT_EQ(Both->State.load(), NodeState::DeletingQueued);
    EXPECT_EQ(G.getPendingCount(), 2U);
    EXPECT_EQ(endNode(G, *Both).size(), 1U);
  }
}

TEST(GCModuleNodeTest, FreedNodeLosesItsId) {
  // Test the free and the reuse of a node.
  //
  //   1.  The id of a freed node finds nothing.
  //   2.  The next node reuses the entry and keeps no old value.
  Graph G;
  int Storage = 0;
  auto *Mod = static_cast<Runtime::Instance::ModuleInstance *>(
      static_cast<void *>(&Storage));
  auto *Provider = makeNode(G);
  ASSERT_NE(Provider, nullptr);
  const auto Created = G.createNode(Mod);
  ASSERT_TRUE(Created);
  auto *Old = *Created;
  EXPECT_EQ(Old->Mod, Mod);
  const uint32_t Index = Old->Index;
  const uint32_t Generation = Old->Generation.load();
  EXPECT_EQ(G.find({Index, Generation}), Old);

  // 1. The id of a freed node finds nothing.
  link(G, *Old, {Provider});
  Old->Word.setEscaped();
  Old->NextEnded = Provider;
  Old->Cascade = Provider;
  EXPECT_EQ(endNode(G, *Old).size(), 1U);
  EXPECT_EQ(G.find({Index, Generation}), nullptr);
  EXPECT_EQ(Old->State.load(), NodeState::Done);
  EXPECT_TRUE(Old->Dead.load());
  EXPECT_EQ(Old->Mod, nullptr);
  EXPECT_EQ(G.getNodeCount(), 1U);

  // 2. The next node reuses the entry and keeps no old value.
  auto *New = makeNode(G);
  ASSERT_EQ(New, Old);
  EXPECT_EQ(New->Index, Index);
  EXPECT_EQ(New->Generation.load(), Generation + 1);
  EXPECT_EQ(G.find({Index, Generation}), nullptr);
  EXPECT_EQ(G.find({Index, Generation + 1}), New);
  expectSame(New->Word.load(), GC::LifetimeWord<2>().load());
  EXPECT_EQ(New->State.load(), NodeState::Live);
  EXPECT_FALSE(New->Dead.load());
  EXPECT_EQ(New->Holds, 0U);
  EXPECT_EQ(New->Mod, nullptr);
  EXPECT_TRUE(New->Providers.empty());
  EXPECT_EQ(New->PendingPrev, nullptr);
  EXPECT_EQ(New->PendingNext, nullptr);
  EXPECT_EQ(New->NextEnded, nullptr);
  EXPECT_EQ(New->Cascade, nullptr);
  EXPECT_EQ(G.getNodeCount(), 2U);
}

TEST(GCModuleNodeTest, OwnerReleaseRacesLastPin) {
  // Test the owner release against the release of the last pin. Exactly one of
  // them ends the node, and the other one reads no freed node. Best-effort
  // race.
  WideGraph G;
  WideGraph::Node *N = nullptr;
  std::atomic<uint32_t> Deletes{0};
  runRace(
      20000,
      [&]() {
        Deletes.store(0);
        N = makeNode(G);
        if (N != nullptr) {
          EXPECT_TRUE(G.addHolder(*N));
        }
      },
      [&]() {
        if (G.releaseOwner(*N)) {
          EXPECT_EQ(endNode(G, *N).size(), 1U);
          ++Deletes;
        }
      },
      [&]() {
        if (G.releaseDependent(*N)) {
          EXPECT_EQ(endNode(G, *N).size(), 1U);
          ++Deletes;
        }
      },
      [&]() {
        EXPECT_EQ(Deletes.load(), 1U);
        EXPECT_EQ(G.getNodeCount(), 0U);
        EXPECT_EQ(G.getPendingCount(), 0U);
      });
}

TEST(GCModuleNodeTest, AdmissionRacesOwnerRelease) {
  // Test an admission against the unlink and the owner release of the provider.
  // The importer misses the provider, or its edge keeps the provider until the
  // importer ends. Best-effort race.
  WideGraph G;
  WideGraph::Node *Importer = nullptr;
  WideGraph::Node *Provider = nullptr;
  std::mutex StoreMtx;
  bool Listed = false;
  bool Added = false;
  std::atomic<uint32_t> Ended{0};
  runRace(
      20000,
      [&]() {
        Listed = true;
        Added = false;
        Ended.store(0);
        Importer = makeNode(G);
        Provider = makeNode(G);
        if (Importer != nullptr) {
          EXPECT_TRUE(G.reserveEdges(*Importer, 1));
        }
      },
      [&]() {
        {
          const std::lock_guard<std::mutex> Lock(StoreMtx);
          Listed = false;
        }
        if (G.releaseOwner(*Provider)) {
          Ended += static_cast<uint32_t>(endNode(G, *Provider).size());
        }
      },
      [&]() {
        const std::lock_guard<std::mutex> Lock(StoreMtx);
        if (Listed) {
          EXPECT_TRUE(G.addEdge(*Importer, *Provider));
          Added = true;
        }
      },
      [&]() {
        EXPECT_EQ(Ended.load(), Added ? 0U : 1U);
        EXPECT_EQ(G.getPendingCount(), Added ? 1U : 0U);
        EXPECT_EQ(G.getNodeCount(), Added ? 2U : 1U);
        EXPECT_TRUE(G.releaseOwner(*Importer));
        EXPECT_EQ(endNode(G, *Importer).size(), Added ? 2U : 1U);
        EXPECT_EQ(G.getPendingCount(), 0U);
        EXPECT_EQ(G.getNodeCount(), 0U);
      });
}

// Creates two nodes on two threads in a graph that has no chunk yet, then
// runs `Check` on the graph.
template <typename GraphT, typename FnT>
void raceGrowth(uint32_t Rounds, FnT &&Check) {
  std::optional<GraphT> G;
  typename GraphT::Node *A = nullptr;
  typename GraphT::Node *B = nullptr;
  runRace(
      Rounds, [&]() { G.emplace(); }, [&]() { A = makeNode(*G); },
      [&]() { B = makeNode(*G); },
      [&]() {
        ASSERT_TRUE(A != nullptr && B != nullptr);
        EXPECT_EQ(A->Index + B->Index, 3U);
        EXPECT_NE(A->Index, B->Index);
        EXPECT_EQ(G->getNodeCount(), 2U);
        Check(*G);
      });
}

// Expects that a graph with two nodes has one chunk of 4096 entries.
template <typename GraphT> void expectOneChunk(GraphT &G) {
#if WASMEDGE_TEST_HAS_ALLOC_FAIL
  // Entry 0 names no node, so the first chunk has room for 4095 nodes.
  for (uint32_t I = 3; I < 4096; ++I) {
    ASSERT_NE(makeNode(G), nullptr);
  }
  // The next node needs a growth, and its allocation fails.
  AllocFail::Allowed = 0;
  const auto Res = G.createNode(nullptr);
  AllocFail::Allowed = -1;
  ASSERT_FALSE(Res);
  EXPECT_EQ(Res.error(), ErrCode::Value::AllocationFailed);
#else
  static_cast<void>(G);
#endif
}

TEST(GCModuleNodeTest, CreationsRaceGrowth) {
  // Test two creations while the table needs a growth. Each one gets a node of
  // its own, also if both threads made a chunk. Best-effort race.
  //
  //   1.  A table with room for one chunk drops the other one.
  //   2.  A table with room for two chunks also adds only one.

  // 1. A table with room for one chunk drops the other one.
  raceGrowth<Graph>(5000, [](Graph &) {});

  // 2. A table with room for two chunks also adds only one.
  using TwoChunks = GC::ModuleGraph<2, GC::NodeId<13, 2>>;
  raceGrowth<TwoChunks>(500, expectOneChunk<TwoChunks>);
}

TEST(GCModuleNodeTest, LastImportersRace) {
  // Test two importers of one pending provider that end on two threads. Exactly
  // one of them ends the provider. Best-effort race.
  WideGraph G;
  WideGraph::Node *First = nullptr;
  WideGraph::Node *Second = nullptr;
  std::atomic<uint32_t> Ended{0};
  const auto End = [&](WideGraph::Node &Importer) {
    EXPECT_TRUE(G.releaseOwner(Importer));
    Ended += static_cast<uint32_t>(endNode(G, Importer).size());
  };
  runRace(
      20000,
      [&]() {
        Ended.store(0);
        First = makeNode(G);
        Second = makeNode(G);
        auto *Provider = makeNode(G);
        ASSERT_TRUE(First != nullptr && Second != nullptr &&
                    Provider != nullptr);
        link(G, *First, {Provider});
        link(G, *Second, {Provider});
        EXPECT_FALSE(G.releaseOwner(*Provider));
        EXPECT_EQ(G.getPendingCount(), 1U);
      },
      [&]() { End(*First); }, [&]() { End(*Second); },
      [&]() {
        EXPECT_EQ(Ended.load(), 3U);
        EXPECT_EQ(G.getPendingCount(), 0U);
        EXPECT_EQ(G.getNodeCount(), 0U);
      });
}

} // namespace
