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
#include "runtime/refheap.h"

#include <array>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string_view>

namespace {

using namespace WasmEdge;
using Runtime::markEscaped;
using Runtime::Instance::ModuleInstance;

class NopHost : public Runtime::HostFunction<NopHost> {
public:
  Expect<void> body(const Runtime::CallingFrame &) { return {}; }
};

// A module whose tags and exceptions the test can make.
class TestModule final : public ModuleInstance {
public:
  using ModuleInstance::addTag;
  using ModuleInstance::exportTag;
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
    auto *Heap = Runtime::RefHeap::getGlobal();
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
    addFunc(C);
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

} // namespace
