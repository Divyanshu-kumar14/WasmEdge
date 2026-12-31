// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

#include "executor/executor.h"

namespace WasmEdge {
namespace Executor {

Expect<void>
Executor::runAtomicNotifyOp(Runtime::StackManager &StackMgr,
                            Runtime::Instance::MemoryInstance &MemInst,
                            const AST::Instruction Instr) {
  ValVariant RawCount = StackMgr.pop();
  ValVariant &RawAddress = StackMgr.getTop();
  const auto AddrType = MemInst.getMemoryType().getLimit().getAddrType();
  uint64_t Address = extractAddr(RawAddress, AddrType);
  EXPECTED_TRY(checkOffsetOverflow(MemInst, Instr, Address, sizeof(uint32_t)));
  Address += Instr.getMemoryOffset();

  if (Address % sizeof(uint32_t) != 0) {
    spdlog::error(ErrCode::Value::UnalignedAtomicAccess);
    spdlog::error(
        ErrInfo::InfoInstruction(Instr.getOpCode(), Instr.getOffset()));
    return Unexpect(ErrCode::Value::UnalignedAtomicAccess);
  }

  uint64_t Count = extractAddr(RawCount, AddressType::I32);
  EXPECTED_TRY(
      auto Total,
      atomicNotify(MemInst, Address, Count).map_error([&Instr](auto E) {
        spdlog::error(E);
        spdlog::error(
            ErrInfo::InfoInstruction(Instr.getOpCode(), Instr.getOffset()));
        return E;
      }));
  RawAddress = emplaceAddr(Total, AddressType::I32);
  return {};
}

Expect<void> Executor::runMemoryFenceOp() {
  std::atomic_thread_fence(std::memory_order_seq_cst);
  return {};
}

Expect<uint64_t>
Executor::atomicNotify(Runtime::Instance::MemoryInstance &MemInst,
                       uint64_t Address, uint64_t Count) noexcept {
  // The error message should be handled by the caller, or the AOT mode will
  // produce the duplicated messages.
  if (!MemInst.checkAccessBound(Address, sizeof(uint32_t))) {
    return Unexpect(ErrCode::Value::MemoryOutOfBounds);
  }

  if (Count == 0) {
    return 0;
  }

  auto &WaiterMapMtx = MemInst.getWaiterMapMutex();
  auto &WaiterMap = MemInst.getWaiterMap();
  auto &DrainingWaiters = MemInst.getDrainingWaiters();
  std::unique_lock<std::mutex> Locker(WaiterMapMtx);
  uint64_t Total = 0;
  auto MapIt = WaiterMap.find(Address);
  if (MapIt == WaiterMap.end()) {
    return Total;
  }
  auto &Queue = MapIt->second;
  while (Total < Count && !Queue.empty()) {
    auto Iterator = Queue.begin();
    bool ShouldNotify = false;
    {
      std::unique_lock<std::mutex> WaiterLocker(Iterator->Mutex);
      if (!Iterator->Notified) {
        Iterator->Notified = true;
        ShouldNotify = true;
      }
    }
    Iterator->Detached = true;
    DrainingWaiters.splice(DrainingWaiters.end(), Queue, Iterator);
    if (ShouldNotify) {
      Iterator->Cond.notify_all();
      ++Total;
    }
  }
  if (Queue.empty()) {
    WaiterMap.erase(MapIt);
  }
  return Total;
}

void Executor::atomicNotifyAll() noexcept {
  if (auto *MemInst = WaitingMemory.load(std::memory_order_acquire)) {
    MemInst->notifyAllWaiters();
  }
}

} // namespace Executor
} // namespace WasmEdge
