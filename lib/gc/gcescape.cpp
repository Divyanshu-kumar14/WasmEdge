// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

#include "runtime/escape.h"

#include "gc/allocator.h"
#include "gc/controller.h"
#include "gc/moduleregistry.h"
#include "runtime/instance/exception.h"
#include "runtime/instance/module.h"
#include "runtime/instance/tag.h"

#include <atomic>
#include <cstdint>

namespace WasmEdge::Runtime::Detail {

void markEscapedObject(uint64_t Off,
                       const Instance::ModuleInstance *Target) noexcept {
  auto *Heap = RefHeap::getGlobal();
  assuming(Heap != nullptr);
  const auto *Header = Heap->getHeader(Off);
  if (Header == nullptr) {
    return;
  }

  uint32_t Index = 0;
  switch (Header->Kind) {
  case HeapKind::Function: {
    Index = Header->GrayNext.load(std::memory_order_seq_cst);
    const auto *Own = Target != nullptr ? Target->getNode() : nullptr;
    if (Own != nullptr && Own->Index == Index) {
      return;
    }
    break;
  }
  case HeapKind::Exception: {
    const auto *Exn = RefVariant::makeException(Off).getExceptionInst();
    if (Exn == nullptr) {
      return;
    }
    const auto *Mod = Exn->getTag()->getModule();
    if (Mod == nullptr || Mod == Target || Mod->getNode() == nullptr) {
      return;
    }
    Index = Mod->getNode()->Index;
    break;
  }
  default:
    return;
  }

  if (Index != 0) {
    Heap->getController()->getAllocator().getModules().markEscaped(Index);
  }
}

} // namespace WasmEdge::Runtime::Detail
