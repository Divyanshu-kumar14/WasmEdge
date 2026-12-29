// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/gc/modulegraph.h - Graph of module nodes -----------------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the module graph of the collector: the nodes of the
/// modules, their provider edges, and the release lock.
///
//===----------------------------------------------------------------------===//
#pragma once

#include "common/errcode.h"
#include "gc/lifetimeword.h"
#include "gc/nodetable.h"
#include "system/allocator.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace WasmEdge {

struct LayoutDigest;

namespace Runtime::Instance {
class ModuleInstance;
} // namespace Runtime::Instance

namespace GC {

/// Progress of a module from its creation to its end.
enum class NodeState : uint8_t {
  /// The owner holds the module.
  Live,
  /// The owner released the module, and a pin or an escape holds it.
  Pending,
  /// One thread must delete the module.
  DeletingQueued,
  /// The destructor of the module runs.
  DeletingRunning,
  /// The module is gone.
  Done
};

/// Nodes and provider edges of all modules. The graph never reads through the
/// module pointer of a node. The `Locked` functions need the release lock. A
/// node lock is taken after the release lock.
template <unsigned PinBits, typename IdT> class ModuleGraph {
public:
  /// Lifetime record of one module. The release lock guards each field that has
  /// no other rule.
  struct Node {
    LifetimeWord<PinBits> Word;
    /// `Generation`, `State`, and `Dead` change only under the release lock. A
    /// thread without the lock can load them with acquire order.
    std::atomic<uint32_t> Generation{0};
    std::atomic<NodeState> State{NodeState::Live};
    /// Whether the functions and containers of the module are gone.
    std::atomic<bool> Dead{false};
    /// Index in the node table. It never changes.
    uint32_t Index = 0;
    /// Count of the users that keep the node after the end of the module.
    uint32_t Holds = 0;
    Runtime::Instance::ModuleInstance *Mod = nullptr;
    /// Node lock.
    std::mutex Mtx;
    /// Distinct modules that this one imports from. Each edge holds one import
    /// pin. The node lock guards the list. Only the thread that instantiates
    /// the module adds to it, so that thread can read it with no lock.
    std::vector<Node *> Providers;
    /// Links of the pending list.
    Node *PendingPrev = nullptr, *PendingNext = nullptr;
    /// Links for the thread that deletes the module.
    Node *NextEnded = nullptr, *Cascade = nullptr;
    /// Link of the free list of the node table.
    Node *NextFree = nullptr;
  };

  ModuleGraph() noexcept = default;
  ModuleGraph(const ModuleGraph &) = delete;
  ModuleGraph &operator=(const ModuleGraph &) = delete;
  /// Frees every node, also those of pending modules.
  ~ModuleGraph() noexcept = default;

  /// Creates a live node with an owner. Returns `AllocationFailed` if there is
  /// no memory or no free index.
  Expect<Node *> createNode(Runtime::Instance::ModuleInstance *Mod) noexcept {
    {
      const ReleaseLock Lock(*this);
      if (Node *N = takeNodeLocked(Mod)) {
        return N;
      }
      assuming(ownsReleaseLock());
      if (Table.isFullLocked()) {
        return Unexpect(ErrCode::Value::AllocationFailed);
      }
    }
    // The lock ends before the growth, which frees its unused memory.
    auto Growth = Table.makeGrowth();
    const ReleaseLock Lock(*this);
    assuming(ownsReleaseLock());
    // Another thread can have grown the table meanwhile.
    if (Node *N = takeNodeLocked(Mod)) {
      return N;
    }
    if (!Growth) {
      return Unexpect(Growth.error());
    }
    Table.growLocked(*Growth);
    if (Node *N = takeNodeLocked(Mod)) {
      return N;
    }
    return Unexpect(ErrCode::Value::AllocationFailed);
  }

  /// Makes room for `Count` more edges of `Importer`. Only the thread that
  /// instantiates the importer calls this. Returns `AllocationFailed` and
  /// changes nothing if there is no memory.
  Expect<void> reserveEdges(Node &Importer, uint32_t Count) noexcept {
    std::vector<Node *> Buffer;
    const size_t Size = Importer.Providers.size();
    if (Importer.Providers.capacity() - Size >= Count) {
      return {};
    }
    if (Count > Buffer.max_size() - Size) {
      return Unexpect(ErrCode::Value::AllocationFailed);
    }
    struct Request {
      std::vector<Node *> &Buffer;
      size_t Room;
    } Req{Buffer, std::min(Buffer.max_size(),
                           Size + std::max(Size, static_cast<size_t>(Count)))};
    if (!WasmEdge::Allocator::tryAllocate(
            [](void *Data) {
              auto &R = *static_cast<Request *>(Data);
              R.Buffer.reserve(R.Room);
            },
            &Req)) {
      return Unexpect(ErrCode::Value::AllocationFailed);
    }
    Buffer.assign(Importer.Providers.begin(), Importer.Providers.end());
    const std::lock_guard<std::mutex> NodeLock(Importer.Mtx);
    Importer.Providers.swap(Buffer);
    return {};
  }

  /// Adds the edge from `Importer` to `Provider` with one import pin, unless it
  /// exists. The two modules differ, because a module never pins itself. The
  /// caller reserved the room and keeps both modules alive. Returns
  /// `ModuleReleased` if the provider is not live and `ModulePinLimit` if its
  /// pin count is full. A failure changes nothing.
  Expect<void> addEdge(Node &Importer, Node &Provider) noexcept {
    assuming(&Importer != &Provider);
    const ReleaseLock Lock(*this);
    if (Provider.State.load(std::memory_order_relaxed) != NodeState::Live) {
      return Unexpect(ErrCode::Value::ModuleReleased);
    }
    const std::lock_guard<std::mutex> NodeLock(Importer.Mtx);
    auto &Providers = Importer.Providers;
    if (std::find(Providers.begin(), Providers.end(), &Provider) !=
        Providers.end()) {
      return {};
    }
    assuming(Providers.size() < Providers.capacity());
    if (!Provider.Word.tryAdd(PinKind::Import)) {
      return Unexpect(ErrCode::Value::ModulePinLimit);
    }
    Providers.push_back(&Provider);
    return {};
  }

  /// Adds one import pin with no edge. The caller keeps the module alive, which
  /// is live or pending. Returns `ModulePinLimit` and changes nothing if the
  /// pin count is full.
  Expect<void> addHolder(Node &N) noexcept {
    const ReleaseLock Lock(*this);
    assuming(N.State.load(std::memory_order_relaxed) == NodeState::Live ||
             N.State.load(std::memory_order_relaxed) == NodeState::Pending);
    if (!N.Word.tryAdd(PinKind::Import)) {
      return Unexpect(ErrCode::Value::ModulePinLimit);
    }
    return {};
  }

  /// Adds one async pin, for a call that runs a function of the module. The
  /// caller keeps the module alive. Returns `ModuleReleased` if the module is
  /// not live and `ModulePinLimit` if its pin count is full. A failure changes
  /// nothing.
  Expect<void> addAsyncPin(Node &N) noexcept {
    const ReleaseLock Lock(*this);
    if (N.State.load(std::memory_order_relaxed) != NodeState::Live) {
      return Unexpect(ErrCode::Value::ModuleReleased);
    }
    if (!N.Word.tryAdd(PinKind::Async)) {
      return Unexpect(ErrCode::Value::ModulePinLimit);
    }
    return {};
  }

  /// Releases one async pin, which the caller holds. The caller never deletes
  /// the module, and another thread can free the node at once. A pending module
  /// with no pin left stays pending: it waits for a module collection, and none
  /// runs yet.
  void releaseAsyncPin(Node &N) noexcept {
    if (N.Word.tryRelease(PinKind::Async)) {
      return;
    }
    const ReleaseLock Lock(*this);
    static_cast<void>(N.Word.releaseSlow(PinKind::Async));
  }

  /// Releases the owner. Returns true if the caller must delete the module. If
  /// not, another thread can free the node at once.
  [[nodiscard]] bool releaseOwner(Node &N) noexcept {
    const ReleaseLock Lock(*this);
    switch (N.Word.releaseOwner()) {
    case OwnerRelease::DeleteNow:
      assuming(N.State.load(std::memory_order_relaxed) == NodeState::Live);
      N.State.store(NodeState::DeletingQueued, std::memory_order_release);
      return true;
    case OwnerRelease::Pending:
      assuming(N.State.load(std::memory_order_relaxed) == NodeState::Live);
      N.State.store(NodeState::Pending, std::memory_order_release);
      linkPendingLocked(N);
      return false;
    case OwnerRelease::Repeated:
      return false;
    }
    assumingUnreachable();
  }

  /// Releases one import pin, which the caller holds. Returns true if the
  /// caller must delete the module. If not, another thread can free the node at
  /// once.
  [[nodiscard]] bool releaseDependent(Node &N) noexcept {
    if (N.Word.tryRelease(PinKind::Import)) {
      return false;
    }
    const ReleaseLock Lock(*this);
    return releaseDependentLocked(N);
  }

  /// Starts the end of a module that is live or that a release told the caller
  /// to delete. The module has no pin. The node stays until `endDelete`.
  void beginDelete(Node &N) noexcept {
    const ReleaseLock Lock(*this);
    assuming(N.State.load(std::memory_order_relaxed) == NodeState::Live ||
             N.State.load(std::memory_order_relaxed) ==
                 NodeState::DeletingQueued);
    assuming(!N.Word.load().hasPins());
    N.State.store(NodeState::DeletingRunning, std::memory_order_release);
    ++N.Holds;
  }

  /// Marks the module as dead and drops its edges. Puts each provider that the
  /// caller must now delete in front of the list `Ended`, which links through
  /// `NextEnded`.
  void endModule(Node &N, Node *&Ended) noexcept {
    // The lock ends before the list, which frees its buffer.
    std::vector<Node *> Providers;
    const ReleaseLock Lock(*this);
    assuming(N.State.load(std::memory_order_relaxed) ==
             NodeState::DeletingRunning);
    N.Dead.store(true, std::memory_order_release);
    {
      const std::lock_guard<std::mutex> NodeLock(N.Mtx);
      Providers.swap(N.Providers);
    }
    for (Node *Provider : Providers) {
      if (releaseDependentLocked(*Provider)) {
        Provider->NextEnded = Ended;
        Ended = Provider;
      }
    }
  }

  /// Ends the delete that `beginDelete` started, after `endModule`. The caller
  /// does not use the node again.
  void endDelete(Node &N) noexcept {
    const ReleaseLock Lock(*this);
    assuming(N.State.load(std::memory_order_relaxed) ==
             NodeState::DeletingRunning);
    assuming(N.Dead.load(std::memory_order_relaxed));
    assuming(N.Holds != 0);
    N.State.store(NodeState::Done, std::memory_order_release);
    N.Mod = nullptr;
    --N.Holds;
    if (N.Holds == 0) {
      assuming(ownsReleaseLock());
      Table.freeLocked(N);
      --NodeCount;
    }
  }

  /// Returns the node of `Id`, or null if the id is not current. Needs no lock.
  /// The caller keeps the module alive while it uses the node.
  Node *find(IdT Id) const noexcept { return Table.find(Id); }

  /// Returns the node at `Index`, the index of a node that was created. Needs
  /// no lock. The caller keeps the module of the node alive while it uses it.
  Node *get(uint32_t Index) const noexcept { return Table.get(Index); }

  /// Returns the count of the nodes that are not freed.
  uint64_t getNodeCount() const noexcept {
    const ReleaseLock Lock(*this);
    return NodeCount;
  }

  /// Returns the count of the pending modules.
  uint64_t getPendingCount() const noexcept {
    const ReleaseLock Lock(*this);
    return PendingCount;
  }

private:
  friend struct WasmEdge::LayoutDigest;

  /// RAII owner of the release lock.
  class ReleaseLock {
  public:
    explicit ReleaseLock(const ModuleGraph &G) noexcept
        : Graph(G), Lock(G.ReleaseMtx) {
      Graph.ReleaseOwner.store(std::this_thread::get_id(),
                               std::memory_order_relaxed);
    }
    ~ReleaseLock() noexcept {
      Graph.ReleaseOwner.store({}, std::memory_order_relaxed);
    }
    ReleaseLock(const ReleaseLock &) = delete;
    ReleaseLock &operator=(const ReleaseLock &) = delete;

  private:
    const ModuleGraph &Graph;
    const std::lock_guard<std::mutex> Lock;
  };
  bool ownsReleaseLock() const noexcept {
    return ReleaseOwner.load(std::memory_order_relaxed) ==
           std::this_thread::get_id();
  }

  /// Takes an entry of the table and makes it a new node. Returns null if the
  /// table has no free entry.
  Node *takeNodeLocked(Runtime::Instance::ModuleInstance *Mod) noexcept {
    assuming(ownsReleaseLock());
    Node *N = Table.takeLocked();
    if (N == nullptr) {
      return nullptr;
    }
    // A reused entry keeps the values of its last module.
    N->Word.reset();
    N->State.store(NodeState::Live, std::memory_order_release);
    N->Dead.store(false, std::memory_order_release);
    N->Holds = 0;
    N->Mod = Mod;
    N->Providers.clear();
    N->PendingPrev = nullptr;
    N->PendingNext = nullptr;
    N->NextEnded = nullptr;
    N->Cascade = nullptr;
    ++NodeCount;
    return N;
  }

  /// Releases one import pin, which the caller holds. Returns true if the
  /// caller must delete the module.
  bool releaseDependentLocked(Node &N) noexcept {
    assuming(ownsReleaseLock());
    if (N.Word.tryRelease(PinKind::Import) ||
        !N.Word.releaseSlow(PinKind::Import)) {
      return false;
    }
    unlinkPendingLocked(N);
    N.State.store(NodeState::DeletingQueued, std::memory_order_release);
    return true;
  }

  void linkPendingLocked(Node &N) noexcept {
    assuming(ownsReleaseLock());
    N.PendingPrev = nullptr;
    N.PendingNext = PendingHead;
    if (PendingHead != nullptr) {
      PendingHead->PendingPrev = &N;
    }
    PendingHead = &N;
    ++PendingCount;
  }

  void unlinkPendingLocked(Node &N) noexcept {
    assuming(ownsReleaseLock());
    assuming(N.State.load(std::memory_order_relaxed) == NodeState::Pending);
    if (N.PendingPrev != nullptr) {
      N.PendingPrev->PendingNext = N.PendingNext;
    } else {
      PendingHead = N.PendingNext;
    }
    if (N.PendingNext != nullptr) {
      N.PendingNext->PendingPrev = N.PendingPrev;
    }
    N.PendingPrev = nullptr;
    N.PendingNext = nullptr;
    --PendingCount;
  }

  /// Release lock. It guards the members below.
  mutable std::mutex ReleaseMtx;
  /// Thread that holds the release lock.
  mutable std::atomic<std::thread::id> ReleaseOwner{std::thread::id()};
  NodeTable<Node, IdT> Table;
  Node *PendingHead = nullptr;
  uint64_t NodeCount = 0;
  uint64_t PendingCount = 0;
};

} // namespace GC
} // namespace WasmEdge
