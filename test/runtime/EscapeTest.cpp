// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/test/runtime/EscapeTest.cpp ------------------------------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Tests for the escape check of the references to functions and tags.
///
//===----------------------------------------------------------------------===//

#include "runtime/escape.h"

#include "ast/type.h"
#include "gc/moduleregistry.h"
#include "runtime/callingframe.h"
#include "runtime/hostfunc.h"
#include "runtime/instance/module.h"
#include "runtime/matcher.h"
#include "runtime/refheap.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>

namespace {

using namespace WasmEdge;
using Runtime::markEscaped;
using Runtime::RefHeap;
using Runtime::Instance::FunctionInstance;
using Runtime::Instance::ModuleInstance;

class NopHost : public Runtime::HostFunction<NopHost> {
public:
  Expect<void> body(const Runtime::CallingFrame &) { return {}; }
};

class SinkHost : public Runtime::HostFunction<SinkHost> {
public:
  Expect<void> body(const Runtime::CallingFrame &, uint32_t) { return {}; }
};

// A function with one parameter of the type (ref null $Idx).
class RefHost : public Runtime::HostFunctionBase {
public:
  RefHost(uint32_t Idx) : Runtime::HostFunctionBase(0) {
    DefType.getCompositeType().getFuncType().getParamTypes().push_back(
        ValType(TypeCode::RefNull, Idx));
  }
  Expect<void> run(const Runtime::CallingFrame &, Span<const ValVariant>,
                   Span<ValVariant>) override {
    return {};
  }
};

// A module whose tags, exceptions, and imports the test can make.
class TestModule final : public ModuleInstance {
public:
  using ModuleInstance::addTag;
  using ModuleInstance::exportTag;
  using ModuleInstance::importHostFunction;
  using ModuleInstance::ModuleInstance;
  using ModuleInstance::newException;
};

RefVariant addFunc(ModuleInstance &Mod) {
  EXPECT_TRUE(Mod.addHostFunc("f", std::make_unique<NopHost>()));
  return RefVariant::makeFunc(Mod.findFuncExports("f"));
}

bool isEscaped(const ModuleInstance &Mod) {
  return Mod.getNode()->Word.load().Escaped;
}

const Runtime::HeapHeader &getHeader(const FunctionInstance &Func) {
  return *RefHeap::getGlobal()->getHeader(Func.getHeapOffset());
}

bool isHandedOut(const FunctionInstance &Func) {
  return (getHeader(Func).State.load() & RefHeap::kHandedOutFlag) != 0;
}

uint32_t getNodeIndex(const FunctionInstance &Func) {
  return getHeader(Func).GrayNext.load();
}

TEST(EscapeTest, MarkEscaped) {
  // Test markEscaped.
  //
  //   1.  A function with no target sets the flag of its module.
  //   2.  A function with another module as target sets only its own module.
  //   3.  A function with its own module as target sets nothing.
  //   4.  An exnref sets the flag of the module of its tag.
  //   5.  Null, i31, extern, struct, and array references set nothing.
  //   6.  A function of a deleted module does nothing.
  //   7.  A second check changes neither the flag nor the pin counts.

  // A function with no target sets the flag of its module.
  {
    ModuleInstance A("a");
    const auto Func = addFunc(A);
    ASSERT_NE(A.getNode(), nullptr);
    EXPECT_FALSE(isEscaped(A));
    markEscaped(Func, nullptr);
    EXPECT_TRUE(isEscaped(A));
  }

  // A function with another module as target sets only its own module.
  {
    ModuleInstance A("a");
    ModuleInstance B("b");
    markEscaped(addFunc(A), &B);
    EXPECT_TRUE(isEscaped(A));
    EXPECT_FALSE(isEscaped(B));
  }

  // A function with its own module as target sets nothing.
  {
    ModuleInstance A("a");
    markEscaped(addFunc(A), &A);
    EXPECT_FALSE(isEscaped(A));
  }

  // An exnref sets the flag of the module of its tag, not of its maker.
  {
    const AST::SubType TagFunc{AST::FunctionType()};
    for (const int Target : {0, 1, 2}) {
      SCOPED_TRACE(Target);
      TestModule A("a");
      TestModule B("b");
      A.addTag(AST::TagType(0, &TagFunc), &TagFunc);
      A.exportTag("t", 0);
      const auto Exn = B.newException(A.findTagExports("t"), {});
      ASSERT_TRUE(Exn);
      const std::array<const ModuleInstance *, 3> Targets{nullptr, &B, &A};
      markEscaped(RefVariant::makeException(*Exn), Targets[Target]);
      EXPECT_EQ(isEscaped(A), Target != 2);
      EXPECT_FALSE(isEscaped(B));
    }
  }

  // Null, i31, extern, struct, and array references set nothing.
  {
    ModuleInstance A("a");
    addFunc(A);
    auto *Heap = RefHeap::getGlobal();
    ASSERT_NE(Heap, nullptr);
    auto Struct = Heap->makeData(Runtime::HeapKind::Struct, 0U, 0U, 16U);
    ASSERT_TRUE(Struct);
    auto Array = Heap->makeData(Runtime::HeapKind::Array, 0U, 1U, 16U);
    ASSERT_TRUE(Array);
    int Host = 0;
    const auto Extern = RefVariant::makeExtern(&Host);
    ASSERT_FALSE(Extern.isNull());
    for (const auto &Ref : {RefVariant(), RefVariant::makeI31(5), Extern,
                            RefVariant::makeStruct(Struct->Slot.getOffset()),
                            RefVariant::makeArray(Array->Slot.getOffset())}) {
      markEscaped(Ref, nullptr);
    }
    EXPECT_FALSE(isEscaped(A));
    RefVariant::releaseExtern(&Host);
  }

  // A function of a deleted module does nothing, also after its slot is reused.
  {
    ModuleInstance B("b");
    addFunc(B);
    std::optional<ModuleInstance> A;
    A.emplace("a");
    const auto Stale = addFunc(*A);
    A.reset();
    markEscaped(Stale, nullptr);
    ModuleInstance C("c");
    const auto Reused = addFunc(C);
    EXPECT_EQ(RefHeap::getSlotOffset(Reused.getOffset()),
              RefHeap::getSlotOffset(Stale.getOffset()));
    markEscaped(Stale, nullptr);
    EXPECT_FALSE(isEscaped(B));
    EXPECT_FALSE(isEscaped(C));
  }

  // A second check changes neither the flag nor the pin counts.
  {
    ModuleInstance A("a");
    const auto Func = addFunc(A);
    ASSERT_TRUE(A.addAsyncPin());
    markEscaped(Func, nullptr);
    const auto First = A.getNode()->Word.load();
    markEscaped(Func, nullptr);
    const auto Second = A.getNode()->Word.load();
    EXPECT_TRUE(Second.Escaped);
    EXPECT_TRUE(Second.Owner);
    EXPECT_FALSE(Second.Pending);
    EXPECT_EQ(Second.ImportPins, First.ImportPins);
    EXPECT_EQ(Second.AsyncPins, 1U);
    A.releaseAsyncPin();
  }
}

TEST(EscapeTest, StandaloneFunction) {
  // Test a function with no module and its adoption.
  //
  //   1.  The check sets the flag of the slot, and a new function in the slot
  //       has it clear.
  //   2.  An adoption after the check sets the flag of the module.
  //   3.  An adoption without a check leaves the flag of the module clear.
  //   4.  The type id is the same before and after the adoption.
  //   5.  A finalized or a pending module refuses the function and changes
  //       nothing, and a live module then takes it.
  //   6.  A pending module does not take a host function either.

  // The check sets the flag of the slot, and a new function has it clear.
  {
    auto Func = FunctionInstance::create(std::make_unique<NopHost>());
    ASSERT_TRUE(Func);
    EXPECT_FALSE(isHandedOut(**Func));
    markEscaped(RefVariant::makeFunc(Func->get()), nullptr);
    EXPECT_TRUE(isHandedOut(**Func));
    EXPECT_EQ(getNodeIndex(**Func), 0U);
    const auto Slot = RefHeap::getSlotOffset((*Func)->getHeapOffset());
    Func->reset();
    auto Next = FunctionInstance::create(std::make_unique<NopHost>());
    ASSERT_TRUE(Next);
    EXPECT_EQ(RefHeap::getSlotOffset((*Next)->getHeapOffset()), Slot);
    EXPECT_FALSE(isHandedOut(**Next));
  }

  // An adoption sets the flag of the module only after a check, and it keeps
  // the type id.
  for (const bool Checked : {true, false}) {
    SCOPED_TRACE(Checked);
    ModuleInstance A("a");
    ModuleInstance B("b");
    addFunc(A);
    auto Func = FunctionInstance::create(std::make_unique<SinkHost>());
    ASSERT_TRUE(Func);
    const auto *const Ptr = Func->get();
    const auto TypeId = Runtime::Matcher::getFuncTypeId(*Ptr);
    ASSERT_TRUE(TypeId.has_value());
    if (Checked) {
      markEscaped(RefVariant::makeFunc(Ptr), &B);
    }
    EXPECT_FALSE(isEscaped(A));
    ASSERT_TRUE(A.addHostFunc("g", std::move(*Func)));
    EXPECT_EQ(isEscaped(A), Checked);
    EXPECT_FALSE(isEscaped(B));
    EXPECT_EQ(getNodeIndex(*Ptr), A.getNode()->Index);
    EXPECT_EQ(Ptr->getTypeIndex(), 1U);
    EXPECT_EQ(Runtime::Matcher::getFuncTypeId(*Ptr), TypeId);
  }

  // A refused function is as before, and a live module then takes it.
  {
    ModuleInstance Finalized("finalized");
    Finalized.finalizeInstantiation();
    auto *const Pending = new ModuleInstance("pending");
    ASSERT_TRUE(Pending->addHolder());
    Pending->terminate();

    auto Func = FunctionInstance::create(std::make_unique<SinkHost>());
    ASSERT_TRUE(Func);
    auto *const Ptr = Func->get();
    const auto TypeId = Runtime::Matcher::getFuncTypeId(*Ptr);
    markEscaped(RefVariant::makeFunc(Ptr), nullptr);
    const std::array<std::pair<ModuleInstance *, ErrCode::Value>, 2> Refusals{
        {{&Finalized, ErrCode::Value::WrongVMWorkflow},
         {Pending, ErrCode::Value::ModuleReleased}}};
    for (const auto &[Mod, Code] : Refusals) {
      SCOPED_TRACE(Mod->getModuleName());
      const auto Res = Mod->addHostFunc("f", std::move(*Func));
      EXPECT_FALSE(Res);
      if (!Res) {
        EXPECT_EQ(Res.error(), Code);
      }
      ASSERT_EQ(Func->get(), Ptr);
      EXPECT_TRUE(isHandedOut(*Ptr));
      EXPECT_EQ(getNodeIndex(*Ptr), 0U);
      EXPECT_EQ(Ptr->getModule(), nullptr);
      EXPECT_EQ(Runtime::Matcher::getFuncTypeId(*Ptr), TypeId);
      EXPECT_FALSE(isEscaped(*Mod));
      EXPECT_EQ(Mod->getFuncExportNum(), 0U);
      EXPECT_TRUE(Mod->getTypeList().empty());
      EXPECT_FALSE(Mod->getHostAddError());
    }

    ModuleInstance Live("live");
    ASSERT_TRUE(Live.addHostFunc("f", std::move(*Func)));
    EXPECT_EQ(Live.findFuncExports("f"), Ptr);
    EXPECT_EQ(getNodeIndex(*Ptr), Live.getNode()->Index);
    EXPECT_TRUE(isEscaped(Live));
    Pending->releaseHolder();
  }

  // A pending module does not take a host function either.
  {
    auto *const Pending = new ModuleInstance("pending");
    ASSERT_TRUE(Pending->addHolder());
    Pending->terminate();
    std::unique_ptr<Runtime::HostFunctionBase> Host =
        std::make_unique<NopHost>();
    const auto Res = Pending->addHostFunc("f", std::move(Host));
    EXPECT_FALSE(Res);
    if (!Res) {
      EXPECT_EQ(Res.error(), ErrCode::Value::ModuleReleased);
    }
    EXPECT_NE(Host, nullptr);
    Pending->releaseHolder();
  }
}

TEST(EscapeTest, AdoptionKeepsType) {
  // Test the adoption of a function whose type names a type index.
  //
  //   1.  A module in which the index names another type refuses the function,
  //       and changes only its recorded error.
  //   2.  A module in which the index names the type itself takes it.
  //   3.  A module takes a function that had no type id.

  // Out of a module, the index 0 names the type itself. Here it names the type
  // of "f".
  ModuleInstance Other("other");
  addFunc(Other);
  auto Func = FunctionInstance::create(std::make_unique<RefHost>(0U));
  ASSERT_TRUE(Func);
  auto *const Ptr = Func->get();
  const auto TypeId = Runtime::Matcher::getFuncTypeId(*Ptr);
  ASSERT_TRUE(TypeId.has_value());
  markEscaped(RefVariant::makeFunc(Ptr), nullptr);
  const auto Res = Other.addHostFunc("g", std::move(*Func));
  ASSERT_FALSE(Res);
  EXPECT_EQ(Res.error(), ErrCode::Value::TypeMismatch);
  EXPECT_EQ(Other.getHostAddError(), ErrCode(ErrCode::Value::TypeMismatch));
  ASSERT_EQ(Func->get(), Ptr);
  EXPECT_EQ(Ptr->getModule(), nullptr);
  EXPECT_EQ(Runtime::Matcher::getFuncTypeId(*Ptr), TypeId);
  EXPECT_EQ(getNodeIndex(*Ptr), 0U);
  EXPECT_TRUE(isHandedOut(*Ptr));
  EXPECT_FALSE(isEscaped(Other));
  EXPECT_EQ(Other.getTypeList().size(), 1U);
  EXPECT_EQ(Other.getFunctionInstances().size(), 1U);
  EXPECT_EQ(Other.getFuncExportNum(), 1U);

  // A module in which the index names the type itself takes it.
  ModuleInstance Same("same");
  ASSERT_TRUE(Same.addHostFunc("g", std::move(*Func)));
  EXPECT_EQ(Same.findFuncExports("g"), Ptr);
  EXPECT_EQ(Runtime::Matcher::getFuncTypeId(*Ptr), TypeId);
  EXPECT_EQ(getNodeIndex(*Ptr), Same.getNode()->Index);
  EXPECT_TRUE(isEscaped(Same));

  // A module takes a function that had no type id. Its next type has the
  // index 1, so the refused type is gone.
  auto Typed = FunctionInstance::create(std::make_unique<RefHost>(1U));
  ASSERT_TRUE(Typed);
  const auto *const TypedPtr = Typed->get();
  EXPECT_FALSE(TypedPtr->getHostCanonicalTypeId().has_value());
  ASSERT_TRUE(Other.addHostFunc("h", std::move(*Typed)));
  EXPECT_EQ(Other.findFuncExports("h"), TypedPtr);
  EXPECT_EQ(TypedPtr->getTypeIndex(), 1U);
}

TEST(EscapeTest, AdoptionRacesMark) {
  // Test the check of a function against its adoption. This is a best-effort
  // race.
  //
  //   1.  In each order, the flag of the module is set after both.
  constexpr uint32_t Rounds = 1000;
  for (uint32_t Round = 0; Round < Rounds; ++Round) {
    ModuleInstance A("a");
    auto Func = FunctionInstance::create(std::make_unique<NopHost>());
    ASSERT_TRUE(Func);
    const auto Ref = RefVariant::makeFunc(Func->get());
    std::atomic<uint32_t> Arrived{0};
    const auto Meet = [&Arrived]() {
      Arrived.fetch_add(1);
      while (Arrived.load() < 2) {
        std::this_thread::yield();
      }
    };
    std::thread Marker([&]() {
      Meet();
      // The adoption is the longer side, so the check starts later and later.
      for (uint32_t I = 0; I < Round; ++I) {
        static_cast<void>(Arrived.load());
      }
      markEscaped(Ref, nullptr);
    });
    Meet();
    const auto Res = A.addHostFunc("f", std::move(*Func));
    Marker.join();
    ASSERT_TRUE(Res);
    ASSERT_TRUE(isEscaped(A)) << Round;
  }
}

TEST(EscapeTest, ImportedHostFunctionHasNoNode) {
  // Test a function that a module imports and does not own.
  //
  //   1.  It has the module and a type of the importer, and no node index.
  //   2.  A check after the end of the importer sets only the flag of the slot.
  std::optional<TestModule> Importer;
  Importer.emplace("importer");
  addFunc(*Importer);
  auto Func = FunctionInstance::create(std::make_unique<SinkHost>());
  ASSERT_TRUE(Func);
  const auto TypeId = Runtime::Matcher::getFuncTypeId(**Func);
  ASSERT_TRUE(Importer->importHostFunction(Func->get()));

  // It has the module and a type of the importer, and no node index.
  EXPECT_EQ((*Func)->getModule(), &*Importer);
  EXPECT_EQ((*Func)->getTypeIndex(), 1U);
  EXPECT_EQ(Runtime::Matcher::getFuncTypeId(**Func), TypeId);
  EXPECT_EQ(getNodeIndex(**Func), 0U);

  // A check after the end of the importer sets only the flag of the slot. The
  // new module can have the node of the importer.
  Importer.reset();
  ModuleInstance Next("next");
  markEscaped(RefVariant::makeFunc(Func->get()), nullptr);
  EXPECT_TRUE(isHandedOut(**Func));
  EXPECT_FALSE(isEscaped(Next));
}

} // namespace
