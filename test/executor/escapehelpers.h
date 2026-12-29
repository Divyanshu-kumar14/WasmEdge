// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/test/executor/escapehelpers.h - Escape check tests -------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the test of the escape check of the instructions that
/// store references. It runs in the interpreter and in compiled code.
///
//===----------------------------------------------------------------------===//
#pragma once

#include "executor/executor.h"
#include "gc/moduleregistry.h"
#include "runtime/callingframe.h"
#include "runtime/hostfunc.h"
#include "runtime/instance/module.h"
#include "runtime/storemgr.h"

#include <gtest/gtest.h>

#include <array>
#include <memory>

namespace WasmEdge {
namespace EscapeTest {

/// An export with the name of an instruction stores the function `$g` of the
/// module in a container of the module "h". "own" stores `$g` only in
/// containers of the module, and "import" stores a function of "h" in one of
/// them. The export "f" declares that function for `ref.func`.
// (module
//   (import "h" "f" (func $f))
//   (import "h" "tab" (table $tab 4 funcref))
//   (import "h" "glob" (global $glob (mut funcref)))
//   (table $own 4 funcref)
//   (table $copy 4 funcref)
//   (export "f" (func $f))
//   (global $mine (mut funcref) (ref.func $g))
//   (elem $seg func $g)
//   (elem (table $own) (i32.const 3) func $g)
//   (func $g)
//   (func (export "table.set")
//     (table.set $tab (i32.const 0) (ref.func $g)))
//   (func (export "table.fill")
//     (table.fill $tab (i32.const 0) (ref.func $g) (i32.const 2)))
//   (func (export "table.grow")
//     (drop (table.grow $tab (ref.func $g) (i32.const 1))))
//   (func (export "global.set")
//     (global.set $glob (ref.func $g)))
//   (func (export "table.init")
//     (table.init $tab $seg (i32.const 0) (i32.const 0) (i32.const 1)))
//   (func (export "table.copy")
//     (table.copy $tab $own (i32.const 0) (i32.const 3) (i32.const 1)))
//   (func (export "own")
//     (table.set $own (i32.const 0) (ref.func $g))
//     (table.fill $own (i32.const 0) (ref.func $g) (i32.const 2))
//     (drop (table.grow $own (ref.func $g) (i32.const 1)))
//     (global.set $mine (ref.func $g))
//     (table.init $own $seg (i32.const 0) (i32.const 0) (i32.const 1))
//     (table.copy $copy $own (i32.const 0) (i32.const 0) (i32.const 4)))
//   (func (export "import")
//     (table.set $own (i32.const 0) (ref.func $f))))
inline const std::array<WasmEdge::Byte, 317> kWasm{
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x04, 0x01, 0x60,
    0x00, 0x00, 0x02, 0x1b, 0x03, 0x01, 0x68, 0x01, 0x66, 0x00, 0x00, 0x01,
    0x68, 0x03, 0x74, 0x61, 0x62, 0x01, 0x70, 0x00, 0x04, 0x01, 0x68, 0x04,
    0x67, 0x6c, 0x6f, 0x62, 0x03, 0x70, 0x01, 0x03, 0x0a, 0x09, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x07, 0x02, 0x70, 0x00,
    0x04, 0x70, 0x00, 0x04, 0x06, 0x06, 0x01, 0x70, 0x01, 0xd2, 0x01, 0x0b,
    0x07, 0x61, 0x09, 0x01, 0x66, 0x00, 0x00, 0x09, 0x74, 0x61, 0x62, 0x6c,
    0x65, 0x2e, 0x73, 0x65, 0x74, 0x00, 0x02, 0x0a, 0x74, 0x61, 0x62, 0x6c,
    0x65, 0x2e, 0x66, 0x69, 0x6c, 0x6c, 0x00, 0x03, 0x0a, 0x74, 0x61, 0x62,
    0x6c, 0x65, 0x2e, 0x67, 0x72, 0x6f, 0x77, 0x00, 0x04, 0x0a, 0x67, 0x6c,
    0x6f, 0x62, 0x61, 0x6c, 0x2e, 0x73, 0x65, 0x74, 0x00, 0x05, 0x0a, 0x74,
    0x61, 0x62, 0x6c, 0x65, 0x2e, 0x69, 0x6e, 0x69, 0x74, 0x00, 0x06, 0x0a,
    0x74, 0x61, 0x62, 0x6c, 0x65, 0x2e, 0x63, 0x6f, 0x70, 0x79, 0x00, 0x07,
    0x03, 0x6f, 0x77, 0x6e, 0x00, 0x08, 0x06, 0x69, 0x6d, 0x70, 0x6f, 0x72,
    0x74, 0x00, 0x09, 0x09, 0x0d, 0x02, 0x01, 0x00, 0x01, 0x01, 0x02, 0x01,
    0x41, 0x03, 0x0b, 0x00, 0x01, 0x01, 0x0a, 0x80, 0x01, 0x09, 0x02, 0x00,
    0x0b, 0x08, 0x00, 0x41, 0x00, 0xd2, 0x01, 0x26, 0x00, 0x0b, 0x0b, 0x00,
    0x41, 0x00, 0xd2, 0x01, 0x41, 0x02, 0xfc, 0x11, 0x00, 0x0b, 0x0a, 0x00,
    0xd2, 0x01, 0x41, 0x01, 0xfc, 0x0f, 0x00, 0x1a, 0x0b, 0x06, 0x00, 0xd2,
    0x01, 0x24, 0x00, 0x0b, 0x0c, 0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x01,
    0xfc, 0x0c, 0x00, 0x00, 0x0b, 0x0c, 0x00, 0x41, 0x00, 0x41, 0x03, 0x41,
    0x01, 0xfc, 0x0e, 0x00, 0x01, 0x0b, 0x31, 0x00, 0x41, 0x00, 0xd2, 0x01,
    0x26, 0x01, 0x41, 0x00, 0xd2, 0x01, 0x41, 0x02, 0xfc, 0x11, 0x01, 0xd2,
    0x01, 0x41, 0x01, 0xfc, 0x0f, 0x01, 0x1a, 0xd2, 0x01, 0x24, 0x01, 0x41,
    0x00, 0x41, 0x00, 0x41, 0x01, 0xfc, 0x0c, 0x00, 0x01, 0x41, 0x00, 0x41,
    0x00, 0x41, 0x04, 0xfc, 0x0e, 0x02, 0x01, 0x0b, 0x08, 0x00, 0x41, 0x00,
    0xd2, 0x00, 0x26, 0x01, 0x0b};

class Nop : public Runtime::HostFunction<Nop> {
public:
  Expect<void> body(const Runtime::CallingFrame &) { return {}; }
};

inline bool isEscaped(const Runtime::Instance::ModuleInstance &Mod) {
  return Mod.getNode()->Word.load().Escaped;
}

/// Test each export in an instance of its own.
///
///   1.  The instantiation sets no flag.
///   2.  A store in a container of "h" sets the flag of the instance only.
///   3.  The stores in its own containers set no flag.
///   4.  A store of an imported function sets the flag of "h" only.
inline void testContainerStoresEscape(const AST::Module &Mod, bool Compiled) {
  struct Case {
    const char *Name;
    bool User;
    bool Host;
  };
  constexpr std::array<Case, 8> Cases{{{"table.set", true, false},
                                       {"table.fill", true, false},
                                       {"table.grow", true, false},
                                       {"global.set", true, false},
                                       {"table.init", true, false},
                                       {"table.copy", true, false},
                                       {"own", false, false},
                                       {"import", false, true}}};
  Executor::Executor Exec{Configure()};
  for (const auto &C : Cases) {
    SCOPED_TRACE(C.Name);
    Runtime::Instance::ModuleInstance Host("h");
    ASSERT_TRUE(Host.addHostFunc("f", std::make_unique<Nop>()));
    ASSERT_TRUE(Host.addHostTable(
        "tab", std::make_unique<Runtime::Instance::TableInstance>(
                   AST::TableType(TypeCode::FuncRef, 4))));
    ASSERT_TRUE(Host.addHostGlobal(
        "glob",
        std::make_unique<Runtime::Instance::GlobalInstance>(
            AST::GlobalType(TypeCode::FuncRef, ValMut::Var), RefVariant())));
    Runtime::StoreManager Store;
    ASSERT_TRUE(Exec.registerModule(Store, Host));
    auto Inst = Exec.instantiateModule(Store, Mod);
    ASSERT_TRUE(Inst);
    EXPECT_FALSE(isEscaped(**Inst));
    EXPECT_FALSE(isEscaped(Host));

    const auto *const Func = (*Inst)->findFuncExports(C.Name);
    ASSERT_NE(Func, nullptr);
    EXPECT_EQ(Func->isCompiledFunction(), Compiled);
    ASSERT_TRUE(Exec.invoke(Func, {}, {}));
    EXPECT_EQ(isEscaped(**Inst), C.User);
    EXPECT_EQ(isEscaped(Host), C.Host);
  }
}

} // namespace EscapeTest
} // namespace WasmEdge
