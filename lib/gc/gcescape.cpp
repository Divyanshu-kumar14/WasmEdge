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
  // The offset gives the kind, because a free of a stale slot can write the
  // kind in the header at the same time. An extern box names no module.
  const auto Kind = RefHeap::getObjectKind(Off).value_or(HeapKind::Free);
  if (Kind != HeapKind::Function && Kind != HeapKind::Exception) {
    return;
  }
  auto *Heap = RefHeap::getGlobal();
  assuming(Heap != nullptr);
  auto *Header = Heap->getHeader(Off);
  if (Header == nullptr) {
    return;
  }

  uint32_t Index = 0;
  switch (Kind) {
  case HeapKind::Function: {
    Index = Header->GrayNext.load(std::memory_order_seq_cst);
    if (Index == 0) {
      // An adoption stores the index and then loads the state word. So it sees
      // the flag, or the second load here sees the index. This also holds if
      // an earlier check set the flag. A canonical function never gets an
      // index, so only its first check writes the slot.
      if ((Header->State.load(std::memory_order_seq_cst) &
           RefHeap::kHandedOutFlag) == 0) {
        Header->State.fetch_or(RefHeap::kHandedOutFlag,
                               std::memory_order_seq_cst);
      }
      Index = Header->GrayNext.load(std::memory_order_seq_cst);
      break;
    }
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
