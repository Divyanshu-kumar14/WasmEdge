// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/gc/moduleregistry.h - Registry of module nodes -----------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the registry of the module nodes of a collector, and the
/// owner that ties a node to its module.
///
//===----------------------------------------------------------------------===//
#pragma once

#include "common/defines.h"
#include "common/errcode.h"
#include "gc/modulegraph.h"
#include "gc/nodetable.h"

#include <cstdint>

namespace WasmEdge {

struct LayoutDigest;

namespace Runtime::Instance {
class ModuleInstance;
} // namespace Runtime::Instance

namespace GC {

/// Id of a module node.
using ModuleId = NodeId<(sizeof(void *) == 8 ? 32 : 24), 32>;
/// Lifetime record of a module.
using ModuleNode = ModuleGraph<30, ModuleId>::Node;

/// Nodes of the modules of one collector. The functions have the contracts of
/// `ModuleGraph`.
class ModuleRegistry {
public:
  WASMEDGE_EXPORT ModuleRegistry() noexcept;
  WASMEDGE_EXPORT ~ModuleRegistry() noexcept;
  ModuleRegistry(const ModuleRegistry &) = delete;
  ModuleRegistry &operator=(const ModuleRegistry &) = delete;

  WASMEDGE_EXPORT Expect<ModuleNode *>
  createNode(Runtime::Instance::ModuleInstance *Mod) noexcept;
  WASMEDGE_EXPORT Expect<void> reserveEdges(ModuleNode &Importer,
                                            uint32_t Count) noexcept;
  WASMEDGE_EXPORT Expect<void> addEdge(ModuleNode &Importer,
                                       ModuleNode &Provider) noexcept;
  WASMEDGE_EXPORT Expect<void> addHolder(ModuleNode &N) noexcept;
  WASMEDGE_EXPORT Expect<void> addAsyncPin(ModuleNode &N) noexcept;
  WASMEDGE_EXPORT void releaseAsyncPin(ModuleNode &N) noexcept;
  [[nodiscard]] WASMEDGE_EXPORT bool releaseOwner(ModuleNode &N) noexcept;
  [[nodiscard]] WASMEDGE_EXPORT bool releaseDependent(ModuleNode &N) noexcept;
  WASMEDGE_EXPORT void beginDelete(ModuleNode &N) noexcept;
  WASMEDGE_EXPORT void endModule(ModuleNode &N, ModuleNode *&Ended) noexcept;
  WASMEDGE_EXPORT void endDelete(ModuleNode &N) noexcept;
  WASMEDGE_EXPORT ModuleNode *find(ModuleId Id) const noexcept;
  /// Sets the escaped flag of the node at `Index`, which is not 0. The caller
  /// keeps the module of the node alive. Takes no lock.
  WASMEDGE_EXPORT void markEscaped(uint32_t Index) noexcept;
  WASMEDGE_EXPORT uint64_t getNodeCount() const noexcept;
  WASMEDGE_EXPORT uint64_t getPendingCount() const noexcept;

private:
  friend struct WasmEdge::LayoutDigest;
  using GraphT = ModuleGraph<30, ModuleId>;

  GraphT Graph;
};

/// RAII owner of the node of one module. It is the first data member of the
/// module, so the node outlives the other members.
class ModuleNodeOwner {
public:
  /// Creates the node of `Mod` in the global heap. If the heap cannot start or
  /// the node cannot be allocated, the module has no node.
  WASMEDGE_EXPORT explicit ModuleNodeOwner(
      Runtime::Instance::ModuleInstance *Mod) noexcept;
  /// Ends the delete that the destructor of the module started. If a
  /// constructor of the module threw, does the whole delete of the node.
  WASMEDGE_EXPORT ~ModuleNodeOwner() noexcept;
  ModuleNodeOwner(const ModuleNodeOwner &) = delete;
  ModuleNodeOwner &operator=(const ModuleNodeOwner &) = delete;

  /// Both are null if the module has no node.
  ModuleRegistry *getRegistry() const noexcept { return Registry; }
  ModuleNode *getNode() const noexcept { return Node; }

private:
  friend struct WasmEdge::LayoutDigest;

  ModuleRegistry *Registry = nullptr;
  ModuleNode *Node = nullptr;
};

} // namespace GC
} // namespace WasmEdge
