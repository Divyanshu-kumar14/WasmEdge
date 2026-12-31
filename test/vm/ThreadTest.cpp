// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright The WasmEdge Authors

//===-- wasmedge/test/vm/ThreadTest.cpp - Multithread test ----------------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains tests for running Executor in parallel.
///
//===----------------------------------------------------------------------===//

#include "common/defines.h"
#include "common/filesystem.h"
#include "common/spdlog.h"
#include "system/fault.h"
#include "vm/vm.h"

#ifdef WASMEDGE_USE_LLVM
#include "../llvm/ScopedTempDirectory.h"
#include "llvm/codegen.h"
#include "llvm/compiler.h"
#endif

#include "gtest/gtest.h"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace std::literals;

TEST(ThreadTest, AtomicWaitNotify) {
  // Test memory.atomic.wait and memory.atomic.notify.
  //
  //   1.  On a 32-bit memory.
  //   2.  On a 64-bit memory.

  // On a 32-bit memory.
  {
    // (module
    //   (memory (export "memory") 1 1 shared)
    //   (func (export "notify") (param i32 i32) (result i32)
    //     (memory.atomic.notify (local.get 0) (local.get 1)))
    //   (func (export "wait32") (param i32 i32 i64) (result i32)
    //     (memory.atomic.wait32 (local.get 0) (local.get 1) (local.get 2)))
    //   (func (export "wait64") (param i32 i64 i64) (result i32)
    //     (memory.atomic.wait64 (local.get 0) (local.get 1) (local.get 2))))
    std::array<WasmEdge::Byte, 122> Wasm{
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x15, 0x03, 0x60,
        0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x60, 0x03, 0x7f, 0x7f, 0x7e, 0x01, 0x7f,
        0x60, 0x03, 0x7f, 0x7e, 0x7e, 0x01, 0x7f, 0x03, 0x04, 0x03, 0x00, 0x01,
        0x02, 0x05, 0x04, 0x01, 0x03, 0x01, 0x01, 0x07, 0x25, 0x04, 0x06, 0x6d,
        0x65, 0x6d, 0x6f, 0x72, 0x79, 0x02, 0x00, 0x06, 0x6e, 0x6f, 0x74, 0x69,
        0x66, 0x79, 0x00, 0x00, 0x06, 0x77, 0x61, 0x69, 0x74, 0x33, 0x32, 0x00,
        0x01, 0x06, 0x77, 0x61, 0x69, 0x74, 0x36, 0x34, 0x00, 0x02, 0x0a, 0x26,
        0x03, 0x0a, 0x00, 0x20, 0x00, 0x20, 0x01, 0xfe, 0x00, 0x02, 0x00, 0x0b,
        0x0c, 0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x01, 0x02, 0x00,
        0x0b, 0x0c, 0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x02, 0x03,
        0x00, 0x0b};
    std::vector<WasmEdge::RunMode> Modes{WasmEdge::RunMode::Interpreter};
#ifdef WASMEDGE_USE_LLVM
    Modes.push_back(WasmEdge::RunMode::JIT);
#endif
    for (const auto Mode : Modes) {
      SCOPED_TRACE(static_cast<unsigned>(Mode));
      WasmEdge::Configure Conf;
      Conf.addProposal(WasmEdge::Proposal::Threads);
      Conf.getRuntimeConfigure().setRunMode(Mode);
      WasmEdge::VM::VM VM(Conf);
      ASSERT_TRUE(VM.loadWasm(Wasm));
      ASSERT_TRUE(VM.validate());
      ASSERT_TRUE(VM.instantiate());
      for (const auto Name : {"notify"sv, "wait32"sv, "wait64"sv}) {
        const auto *FuncInst = VM.getActiveModule()->findFuncExports(Name);
        ASSERT_NE(FuncInst, nullptr) << Name;
        EXPECT_EQ(FuncInst->isCompiledFunction(),
                  Mode == WasmEdge::RunMode::JIT)
            << Name;
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(4), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(0));
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65532), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(0));
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65533), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(),
                  WasmEdge::ErrCode::Value::UnalignedAtomicAccess);
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65536), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65532), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(0), UINT32_C(0), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(2));
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65533), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(),
                  WasmEdge::ErrCode::Value::UnalignedAtomicAccess);
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65536), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("wait64",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65528), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
      {
        auto Result = VM.execute("wait64",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65532), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(),
                  WasmEdge::ErrCode::Value::UnalignedAtomicAccess);
      }
      {
        auto Result = VM.execute("wait64",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT32_C(65536), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
    }
  }

  // On a 64-bit memory.
  {
    // (module
    //   (memory (export "memory") i64 1 1 shared)
    //   (func (export "notify") (param i64 i32) (result i32)
    //     (memory.atomic.notify (local.get 0) (local.get 1)))
    //   (func (export "notify-offset") (param i64 i32) (result i32)
    //     (memory.atomic.notify offset=4 (local.get 0) (local.get 1)))
    //   (func (export "notify-wrapped-count") (param i64) (result i32)
    //     (memory.atomic.notify (local.get 0)
    //       (i32.wrap_i64 (i64.const 8589934593))))
    //   (func (export "wait32") (param i64 i32 i64) (result i32)
    //     (memory.atomic.wait32 (local.get 0) (local.get 1) (local.get 2)))
    //   (func (export "wait32-offset") (param i64 i32 i64) (result i32)
    //     (memory.atomic.wait32 offset=4
    //       (local.get 0) (local.get 1) (local.get 2)))
    //   (func (export "wait64") (param i64 i64 i64) (result i32)
    //     (memory.atomic.wait64 (local.get 0) (local.get 1) (local.get 2)))
    //   (func (export "wait64-offset") (param i64 i64 i64) (result i32)
    //     (memory.atomic.wait64 offset=8
    //       (local.get 0) (local.get 1) (local.get 2))))
    std::array<WasmEdge::Byte, 255> Wasm{
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x1a, 0x04, 0x60,
        0x02, 0x7e, 0x7f, 0x01, 0x7f, 0x60, 0x01, 0x7e, 0x01, 0x7f, 0x60, 0x03,
        0x7e, 0x7f, 0x7e, 0x01, 0x7f, 0x60, 0x03, 0x7e, 0x7e, 0x7e, 0x01, 0x7f,
        0x03, 0x08, 0x07, 0x00, 0x00, 0x01, 0x02, 0x02, 0x03, 0x03, 0x05, 0x04,
        0x01, 0x07, 0x01, 0x01, 0x07, 0x6c, 0x08, 0x06, 0x6d, 0x65, 0x6d, 0x6f,
        0x72, 0x79, 0x02, 0x00, 0x06, 0x6e, 0x6f, 0x74, 0x69, 0x66, 0x79, 0x00,
        0x00, 0x0d, 0x6e, 0x6f, 0x74, 0x69, 0x66, 0x79, 0x2d, 0x6f, 0x66, 0x66,
        0x73, 0x65, 0x74, 0x00, 0x01, 0x14, 0x6e, 0x6f, 0x74, 0x69, 0x66, 0x79,
        0x2d, 0x77, 0x72, 0x61, 0x70, 0x70, 0x65, 0x64, 0x2d, 0x63, 0x6f, 0x75,
        0x6e, 0x74, 0x00, 0x02, 0x06, 0x77, 0x61, 0x69, 0x74, 0x33, 0x32, 0x00,
        0x03, 0x0d, 0x77, 0x61, 0x69, 0x74, 0x33, 0x32, 0x2d, 0x6f, 0x66, 0x66,
        0x73, 0x65, 0x74, 0x00, 0x04, 0x06, 0x77, 0x61, 0x69, 0x74, 0x36, 0x34,
        0x00, 0x05, 0x0d, 0x77, 0x61, 0x69, 0x74, 0x36, 0x34, 0x2d, 0x6f, 0x66,
        0x66, 0x73, 0x65, 0x74, 0x00, 0x06, 0x0a, 0x5b, 0x07, 0x0a, 0x00, 0x20,
        0x00, 0x20, 0x01, 0xfe, 0x00, 0x02, 0x00, 0x0b, 0x0a, 0x00, 0x20, 0x00,
        0x20, 0x01, 0xfe, 0x00, 0x02, 0x04, 0x0b, 0x0f, 0x00, 0x20, 0x00, 0x42,
        0x81, 0x80, 0x80, 0x80, 0x20, 0xa7, 0xfe, 0x00, 0x02, 0x00, 0x0b, 0x0c,
        0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x01, 0x02, 0x00, 0x0b,
        0x0c, 0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x01, 0x02, 0x04,
        0x0b, 0x0c, 0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x02, 0x03,
        0x00, 0x0b, 0x0c, 0x00, 0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x02,
        0x03, 0x08, 0x0b};
    std::vector<WasmEdge::RunMode> Modes{WasmEdge::RunMode::Interpreter};
#ifdef WASMEDGE_USE_LLVM
    Modes.push_back(WasmEdge::RunMode::JIT);
#endif
    for (const auto Mode : Modes) {
      SCOPED_TRACE(static_cast<unsigned>(Mode));
      WasmEdge::Configure Conf;
      Conf.addProposal(WasmEdge::Proposal::Threads);
      Conf.getRuntimeConfigure().setRunMode(Mode);
      WasmEdge::VM::VM VM(Conf);
      ASSERT_TRUE(VM.loadWasm(Wasm));
      ASSERT_TRUE(VM.validate());
      ASSERT_TRUE(VM.instantiate());
      for (const auto Name :
           {"notify"sv, "notify-offset"sv, "wait32"sv, "wait32-offset"sv,
            "wait64"sv, "wait64-offset"sv}) {
        const auto *FuncInst = VM.getActiveModule()->findFuncExports(Name);
        ASSERT_NE(FuncInst, nullptr) << Name;
        EXPECT_EQ(FuncInst->isCompiledFunction(),
                  Mode == WasmEdge::RunMode::JIT)
            << Name;
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(4), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(0));
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65532), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(0));
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65533), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(),
                  WasmEdge::ErrCode::Value::UnalignedAtomicAccess);
      }
      {
        auto Result = VM.execute("notify",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65536), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("notify-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65528), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(0));
      }
      {
        auto Result = VM.execute("notify-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65532), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("notify-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(0xFFFFFFFFFFFFFFFC), UINT32_C(1)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65532), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(0), UINT32_C(0), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(2));
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65533), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(),
                  WasmEdge::ErrCode::Value::UnalignedAtomicAccess);
      }
      {
        auto Result = VM.execute("wait32",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65536), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("wait32-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65528), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
      {
        auto Result = VM.execute("wait32-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65532), UINT32_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I32),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute(
            "wait32-offset",
            std::initializer_list<WasmEdge::ValVariant>{
                UINT64_C(0xFFFFFFFFFFFFFFFC), UINT32_C(1), UINT64_C(0)},
            {WasmEdge::ValType(WasmEdge::TypeCode::I64),
             WasmEdge::ValType(WasmEdge::TypeCode::I32),
             WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("wait64",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65528), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
      {
        auto Result = VM.execute("wait64",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65532), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(),
                  WasmEdge::ErrCode::Value::UnalignedAtomicAccess);
      }
      {
        auto Result = VM.execute("wait64",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65536), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute("wait64-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65520), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
      {
        auto Result = VM.execute("wait64-offset",
                                 std::initializer_list<WasmEdge::ValVariant>{
                                     UINT64_C(65528), UINT64_C(1), UINT64_C(0)},
                                 {WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64),
                                  WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      {
        auto Result = VM.execute(
            "wait64-offset",
            std::initializer_list<WasmEdge::ValVariant>{
                UINT64_C(0xFFFFFFFFFFFFFFF8), UINT64_C(1), UINT64_C(0)},
            {WasmEdge::ValType(WasmEdge::TypeCode::I64),
             WasmEdge::ValType(WasmEdge::TypeCode::I64),
             WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_FALSE(Result);
        EXPECT_EQ(Result.error(), WasmEdge::ErrCode::Value::MemoryOutOfBounds);
      }
      auto *MemInst = VM.getActiveModule()->findMemoryExports("memory");
      ASSERT_NE(MemInst, nullptr);
      {
        std::unique_lock<std::mutex> Locker(MemInst->getWaiterMapMutex());
        auto &WaiterMap = MemInst->getWaiterMap();
        WaiterMap[UINT64_C(8)].emplace_back();
        WaiterMap[UINT64_C(8)].emplace_back();
      }
      {
        auto Result =
            VM.execute("notify-wrapped-count",
                       std::initializer_list<WasmEdge::ValVariant>{UINT64_C(8)},
                       {WasmEdge::ValType(WasmEdge::TypeCode::I64)});
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I32);
        EXPECT_EQ((*Result)[0].first.get<uint32_t>(), UINT32_C(1));
      }
    }
  }
}

#ifdef WASMEDGE_USE_LLVM
TEST(ThreadTest, IndependentCompilersRunConcurrently) {
  // (module (func (export "value") (result i32) (i32.const 11)))
  // (module (func (export "value") (result i32) (i32.const 29)))
  const std::array<std::array<WasmEdge::Byte, 38>, 2> Modules{{
      {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05,
       0x01, 0x60, 0x00, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x07,
       0x09, 0x01, 0x05, 0x76, 0x61, 0x6c, 0x75, 0x65, 0x00, 0x00,
       0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x0b, 0x0b},
      {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x05,
       0x01, 0x60, 0x00, 0x01, 0x7f, 0x03, 0x02, 0x01, 0x00, 0x07,
       0x09, 0x01, 0x05, 0x76, 0x61, 0x6c, 0x75, 0x65, 0x00, 0x00,
       0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x1d, 0x0b},
  }};
  constexpr std::array<uint32_t, 2> ExpectedValues{11, 29};
  constexpr size_t Iterations = 8;
  const WasmEdge::LLVM::Test::ScopedTempDirectory Root(
      "wasmedge-concurrent-compiler-");
  // A failed launch destroys Start first, which releases the launched workers.
  std::array<std::future<bool>, 2> Results;
  std::promise<void> Start;
  const auto Ready = Start.get_future().share();
  for (size_t Thread = 0; Thread < Results.size(); ++Thread) {
    Results[Thread] = std::async(std::launch::async, [&, Ready, Thread] {
      Ready.wait();
      for (size_t Iteration = 0; Iteration < Iterations; ++Iteration) {
        WasmEdge::Configure Conf;
        Conf.getCompilerConfigure().setOutputFormat(
            WasmEdge::CompilerConfigure::OutputFormat::Native);
        Conf.getCompilerConfigure().setOptimizationLevel(
            WasmEdge::CompilerConfigure::OptimizationLevel::O0);
        Conf.getCompilerConfigure().setNativeLinker(true);
        Conf.getRuntimeConfigure().setRunMode(WasmEdge::RunMode::AOT);
        WasmEdge::Loader::Loader Loader(Conf);
        WasmEdge::Validator::Validator Validator(Conf);
        WasmEdge::LLVM::Compiler Compiler(Conf);
        WasmEdge::LLVM::CodeGen CodeGen(Conf);
        const auto Path = Root.getPath() /
                          ("output-" + std::to_string(Thread) + "-" +
                           std::to_string(Iteration) + WASMEDGE_LIB_EXTENSION);
        auto Module = Loader.parseModule(Modules[Thread]);
        if (!Module || !Validator.validate(**Module)) {
          return false;
        }
        auto Data = Compiler.compile(
            **Module, WasmEdge::LLVM::Compiler::Consumer::CodeGen);
        if (!Data ||
            !CodeGen.codegen(Modules[Thread], std::move(*Data), Path)) {
          return false;
        }
        WasmEdge::VM::VM VM(Conf);
        if (!VM.loadWasm(Path) || !VM.validate() || !VM.instantiate()) {
          return false;
        }
        auto Result = VM.execute("value");
        if (!Result || Result->size() != 1 ||
            (*Result)[0].first.get<uint32_t>() != ExpectedValues[Thread]) {
          return false;
        }
        VM.cleanup();
        std::error_code Error;
        if (!std::filesystem::remove(Path, Error) || Error) {
          return false;
        }
      }
      return true;
    });
  }
  Start.set_value();
  for (auto &Result : Results) {
    if (Result.wait_for(std::chrono::seconds(60)) !=
        std::future_status::ready) {
      std::cerr << "concurrent AOT compilation did not finish in 60 seconds\n";
      std::_Exit(EXIT_FAILURE);
    }
    EXPECT_TRUE(Result.get());
  }
}
#endif

// Concurrent asynchronous executions give the right answers with and without
// the statistics, in the interpreter and from an AOT-compiled library.
TEST(ThreadTest, AsyncExecute) {
  // Mersenne Twister 19937 module exporting "mt19937" (SIMD), see mt19937.c.
  std::array<WasmEdge::Byte, 1481> Wasm{
      0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x01, 0x60,
      0x03, 0x7f, 0x7e, 0x7e, 0x01, 0x7e, 0x03, 0x02, 0x01, 0x00, 0x05, 0x03,
      0x01, 0x00, 0x01, 0x07, 0x0b, 0x01, 0x07, 0x6d, 0x74, 0x31, 0x39, 0x39,
      0x33, 0x37, 0x00, 0x00, 0x0a, 0x9e, 0x0b, 0x01, 0x9b, 0x0b, 0x03, 0x02,
      0x7f, 0x03, 0x7e, 0x01, 0x7b, 0x20, 0x00, 0x20, 0x01, 0x37, 0x03, 0x00,
      0x20, 0x00, 0x41, 0x20, 0x6a, 0x21, 0x03, 0x42, 0x01, 0x21, 0x06, 0x42,
      0x04, 0x21, 0x05, 0x03, 0x7e, 0x20, 0x03, 0x41, 0x18, 0x6b, 0x20, 0x05,
      0x20, 0x01, 0x42, 0x3e, 0x88, 0x20, 0x01, 0x85, 0x42, 0xad, 0xfe, 0xd5,
      0xe4, 0xd4, 0x85, 0xfd, 0xa8, 0xd8, 0x00, 0x7e, 0x7c, 0x42, 0x03, 0x7d,
      0x22, 0x01, 0x37, 0x03, 0x00, 0x20, 0x03, 0x41, 0x10, 0x6b, 0x20, 0x05,
      0x20, 0x01, 0x42, 0x3e, 0x88, 0x20, 0x01, 0x85, 0x42, 0xad, 0xfe, 0xd5,
      0xe4, 0xd4, 0x85, 0xfd, 0xa8, 0xd8, 0x00, 0x7e, 0x7c, 0x42, 0x02, 0x7d,
      0x22, 0x01, 0x37, 0x03, 0x00, 0x20, 0x03, 0x41, 0x08, 0x6b, 0x20, 0x05,
      0x20, 0x01, 0x42, 0x3e, 0x88, 0x20, 0x01, 0x85, 0x42, 0xad, 0xfe, 0xd5,
      0xe4, 0xd4, 0x85, 0xfd, 0xa8, 0xd8, 0x00, 0x7e, 0x7c, 0x42, 0x01, 0x7d,
      0x22, 0x01, 0x37, 0x03, 0x00, 0x20, 0x05, 0x42, 0xb8, 0x02, 0x51, 0x04,
      0x7e, 0x20, 0x00, 0x42, 0xb8, 0x02, 0x37, 0x03, 0xc0, 0x13, 0x02, 0x40,
      0x20, 0x02, 0x50, 0x04, 0x40, 0x42, 0x00, 0x21, 0x02, 0x42, 0xb8, 0x02,
      0x21, 0x05, 0x0c, 0x01, 0x0b, 0x42, 0x00, 0x21, 0x01, 0x03, 0x40, 0x42,
      0x9c, 0x01, 0x21, 0x05, 0x20, 0x00, 0x21, 0x03, 0x03, 0x40, 0x20, 0x03,
      0x20, 0x03, 0xfd, 0x00, 0x03, 0x08, 0x22, 0x08, 0xfd, 0x0c, 0xfe, 0xff,
      0xff, 0x7f, 0x00, 0x00, 0x00, 0x00, 0xfe, 0xff, 0xff, 0x7f, 0x00, 0x00,
      0x00, 0x00, 0xfd, 0x4e, 0x20, 0x03, 0xfd, 0x00, 0x03, 0x00, 0xfd, 0x0c,
      0x00, 0x00, 0x00, 0x80, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x80,
      0xff, 0xff, 0xff, 0xff, 0xfd, 0x4e, 0xfd, 0x50, 0x41, 0x01, 0xfd, 0xcd,
      0x01, 0x20, 0x03, 0x41, 0xe0, 0x09, 0x6a, 0xfd, 0x00, 0x03, 0x00, 0xfd,
      0x51, 0xfd, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0x0c, 0xe9, 0x19, 0x66,
      0xa9, 0x5a, 0x6f, 0x02, 0xb5, 0xe9, 0x19, 0x66, 0xa9, 0x5a, 0x6f, 0x02,
      0xb5, 0xfd, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x08, 0xfd, 0x0c, 0x01,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0xfd, 0x4e, 0xfd, 0xd6, 0x01, 0xfd, 0x52, 0xfd, 0x51,
      0xfd, 0x0b, 0x03, 0x00, 0x20, 0x03, 0x41, 0x10, 0x6a, 0x21, 0x03, 0x20,
      0x05, 0x42, 0x02, 0x7d, 0x22, 0x05, 0x42, 0x00, 0x52, 0x0d, 0x00, 0x0b,
      0x42, 0x9a, 0x01, 0x21, 0x05, 0x20, 0x00, 0x21, 0x03, 0x03, 0x40, 0x20,
      0x03, 0x41, 0xe0, 0x09, 0x6a, 0x22, 0x04, 0x20, 0x03, 0x41, 0xe8, 0x09,
      0x6a, 0xfd, 0x00, 0x03, 0x00, 0x22, 0x08, 0xfd, 0x0c, 0xfe, 0xff, 0xff,
      0x7f, 0x00, 0x00, 0x00, 0x00, 0xfe, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00,
      0x00, 0xfd, 0x4e, 0x20, 0x04, 0xfd, 0x00, 0x03, 0x00, 0xfd, 0x0c, 0x00,
      0x00, 0x00, 0x80, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x80, 0xff,
      0xff, 0xff, 0xff, 0xfd, 0x4e, 0xfd, 0x50, 0x41, 0x01, 0xfd, 0xcd, 0x01,
      0x20, 0x03, 0xfd, 0x00, 0x03, 0x00, 0xfd, 0x51, 0xfd, 0x0c, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0xfd, 0x0c, 0xe9, 0x19, 0x66, 0xa9, 0x5a, 0x6f, 0x02, 0xb5,
      0xe9, 0x19, 0x66, 0xa9, 0x5a, 0x6f, 0x02, 0xb5, 0x20, 0x08, 0xfd, 0x0c,
      0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0xfd, 0x4e, 0xfd, 0x0c, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xfd, 0xd6, 0x01, 0xfd, 0x52, 0xfd, 0x51, 0xfd, 0x0b, 0x03, 0x00, 0x20,
      0x03, 0x41, 0x10, 0x6a, 0x21, 0x03, 0x20, 0x05, 0x42, 0x02, 0x7d, 0x22,
      0x05, 0x42, 0x00, 0x52, 0x0d, 0x00, 0x0b, 0x42, 0x00, 0x21, 0x05, 0x20,
      0x00, 0x42, 0x00, 0x37, 0x03, 0xc0, 0x13, 0x20, 0x00, 0x42, 0x00, 0x20,
      0x00, 0x29, 0x03, 0xb8, 0x13, 0x22, 0x06, 0x42, 0x01, 0x83, 0x7d, 0x42,
      0xe9, 0xb3, 0x98, 0xcb, 0xaa, 0xeb, 0x9b, 0x81, 0xb5, 0x7f, 0x83, 0x20,
      0x00, 0x29, 0x03, 0xd0, 0x09, 0x20, 0x06, 0x42, 0xfe, 0xff, 0xff, 0xff,
      0x07, 0x83, 0x20, 0x00, 0x29, 0x03, 0xb0, 0x13, 0x42, 0x80, 0x80, 0x80,
      0x80, 0x78, 0x83, 0x84, 0x42, 0x01, 0x88, 0x85, 0x85, 0x37, 0x03, 0xb0,
      0x13, 0x20, 0x00, 0x42, 0x00, 0x20, 0x00, 0x29, 0x03, 0x00, 0x22, 0x07,
      0x42, 0x01, 0x83, 0x7d, 0x42, 0xe9, 0xb3, 0x98, 0xcb, 0xaa, 0xeb, 0x9b,
      0x81, 0xb5, 0x7f, 0x83, 0x20, 0x00, 0x29, 0x03, 0xd8, 0x09, 0x20, 0x07,
      0x42, 0xfe, 0xff, 0xff, 0xff, 0x07, 0x83, 0x20, 0x06, 0x42, 0x80, 0x80,
      0x80, 0x80, 0x78, 0x83, 0x84, 0x42, 0x01, 0x88, 0x85, 0x85, 0x37, 0x03,
      0xb8, 0x13, 0x20, 0x01, 0x20, 0x02, 0x7c, 0x21, 0x02, 0x42, 0xc8, 0x7d,
      0x21, 0x01, 0x20, 0x02, 0x42, 0xb8, 0x02, 0x56, 0x0d, 0x00, 0x0b, 0x0b,
      0x20, 0x00, 0x20, 0x02, 0x20, 0x05, 0x7c, 0x22, 0x05, 0x37, 0x03, 0xc0,
      0x13, 0x20, 0x05, 0x42, 0xb8, 0x02, 0x5a, 0x04, 0x40, 0x42, 0x9c, 0x01,
      0x21, 0x05, 0x20, 0x00, 0x21, 0x03, 0x03, 0x40, 0x20, 0x03, 0x20, 0x03,
      0xfd, 0x00, 0x03, 0x08, 0x22, 0x08, 0xfd, 0x0c, 0xfe, 0xff, 0xff, 0x7f,
      0x00, 0x00, 0x00, 0x00, 0xfe, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x00,
      0xfd, 0x4e, 0x20, 0x03, 0xfd, 0x00, 0x03, 0x00, 0xfd, 0x0c, 0x00, 0x00,
      0x00, 0x80, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff,
      0xff, 0xff, 0xfd, 0x4e, 0xfd, 0x50, 0x41, 0x01, 0xfd, 0xcd, 0x01, 0x20,
      0x03, 0x41, 0xe0, 0x09, 0x6a, 0xfd, 0x00, 0x03, 0x00, 0xfd, 0x51, 0xfd,
      0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0x0c, 0xe9, 0x19, 0x66, 0xa9, 0x5a,
      0x6f, 0x02, 0xb5, 0xe9, 0x19, 0x66, 0xa9, 0x5a, 0x6f, 0x02, 0xb5, 0xfd,
      0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x08, 0xfd, 0x0c, 0x01, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0xfd, 0x4e, 0xfd, 0xd6, 0x01, 0xfd, 0x52, 0xfd, 0x51, 0xfd, 0x0b,
      0x03, 0x00, 0x20, 0x03, 0x41, 0x10, 0x6a, 0x21, 0x03, 0x20, 0x05, 0x42,
      0x02, 0x7d, 0x22, 0x05, 0x42, 0x00, 0x52, 0x0d, 0x00, 0x0b, 0x42, 0x9a,
      0x01, 0x21, 0x05, 0x20, 0x00, 0x21, 0x03, 0x03, 0x40, 0x20, 0x03, 0x41,
      0xe0, 0x09, 0x6a, 0x22, 0x04, 0x20, 0x03, 0x41, 0xe8, 0x09, 0x6a, 0xfd,
      0x00, 0x03, 0x00, 0x22, 0x08, 0xfd, 0x0c, 0xfe, 0xff, 0xff, 0x7f, 0x00,
      0x00, 0x00, 0x00, 0xfe, 0xff, 0xff, 0x7f, 0x00, 0x00, 0x00, 0x00, 0xfd,
      0x4e, 0x20, 0x04, 0xfd, 0x00, 0x03, 0x00, 0xfd, 0x0c, 0x00, 0x00, 0x00,
      0x80, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x80, 0xff, 0xff, 0xff,
      0xff, 0xfd, 0x4e, 0xfd, 0x50, 0x41, 0x01, 0xfd, 0xcd, 0x01, 0x20, 0x03,
      0xfd, 0x00, 0x03, 0x00, 0xfd, 0x51, 0xfd, 0x0c, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xfd, 0x0c, 0xe9, 0x19, 0x66, 0xa9, 0x5a, 0x6f, 0x02, 0xb5, 0xe9, 0x19,
      0x66, 0xa9, 0x5a, 0x6f, 0x02, 0xb5, 0x20, 0x08, 0xfd, 0x0c, 0x01, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0xfd, 0x4e, 0xfd, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfd, 0xd6,
      0x01, 0xfd, 0x52, 0xfd, 0x51, 0xfd, 0x0b, 0x03, 0x00, 0x20, 0x03, 0x41,
      0x10, 0x6a, 0x21, 0x03, 0x20, 0x05, 0x42, 0x02, 0x7d, 0x22, 0x05, 0x42,
      0x00, 0x52, 0x0d, 0x00, 0x0b, 0x20, 0x00, 0x42, 0x00, 0x20, 0x00, 0x29,
      0x03, 0xb8, 0x13, 0x22, 0x01, 0x42, 0x01, 0x83, 0x7d, 0x42, 0xe9, 0xb3,
      0x98, 0xcb, 0xaa, 0xeb, 0x9b, 0x81, 0xb5, 0x7f, 0x83, 0x20, 0x00, 0x29,
      0x03, 0xd0, 0x09, 0x20, 0x01, 0x42, 0xfe, 0xff, 0xff, 0xff, 0x07, 0x83,
      0x20, 0x00, 0x29, 0x03, 0xb0, 0x13, 0x42, 0x80, 0x80, 0x80, 0x80, 0x78,
      0x83, 0x84, 0x42, 0x01, 0x88, 0x85, 0x85, 0x37, 0x03, 0xb0, 0x13, 0x20,
      0x00, 0x42, 0x00, 0x20, 0x00, 0x29, 0x03, 0x00, 0x22, 0x02, 0x42, 0x01,
      0x83, 0x7d, 0x42, 0xe9, 0xb3, 0x98, 0xcb, 0xaa, 0xeb, 0x9b, 0x81, 0xb5,
      0x7f, 0x83, 0x20, 0x00, 0x29, 0x03, 0xd8, 0x09, 0x20, 0x02, 0x42, 0xfe,
      0xff, 0xff, 0xff, 0x07, 0x83, 0x20, 0x01, 0x42, 0x80, 0x80, 0x80, 0x80,
      0x78, 0x83, 0x84, 0x42, 0x01, 0x88, 0x85, 0x85, 0x37, 0x03, 0xb8, 0x13,
      0x42, 0x00, 0x21, 0x05, 0x0b, 0x20, 0x00, 0x20, 0x05, 0x42, 0x01, 0x7c,
      0x37, 0x03, 0xc0, 0x13, 0x20, 0x00, 0x20, 0x05, 0xa7, 0x41, 0x03, 0x74,
      0x6a, 0x29, 0x03, 0x00, 0x22, 0x01, 0x42, 0x1d, 0x88, 0x42, 0xd5, 0xaa,
      0xd5, 0xaa, 0xd5, 0x00, 0x83, 0x20, 0x01, 0x85, 0x22, 0x01, 0x42, 0x11,
      0x86, 0x42, 0x80, 0x80, 0x98, 0xed, 0xfe, 0xff, 0x9f, 0xeb, 0xf1, 0x00,
      0x83, 0x20, 0x01, 0x85, 0x22, 0x01, 0x42, 0x25, 0x86, 0x42, 0x80, 0x80,
      0x80, 0x80, 0x80, 0xdc, 0xfb, 0x7b, 0x83, 0x20, 0x01, 0x85, 0x22, 0x01,
      0x42, 0x2b, 0x88, 0x20, 0x01, 0x85, 0x05, 0x20, 0x06, 0x42, 0x03, 0x7c,
      0x21, 0x07, 0x20, 0x03, 0x20, 0x01, 0x42, 0x3e, 0x88, 0x20, 0x01, 0x85,
      0x42, 0xad, 0xfe, 0xd5, 0xe4, 0xd4, 0x85, 0xfd, 0xa8, 0xd8, 0x00, 0x7e,
      0x22, 0x01, 0x20, 0x05, 0x7c, 0x37, 0x03, 0x00, 0x20, 0x03, 0x41, 0x20,
      0x6a, 0x21, 0x03, 0x20, 0x05, 0x42, 0x04, 0x7c, 0x21, 0x05, 0x20, 0x06,
      0x42, 0x04, 0x7c, 0x21, 0x06, 0x20, 0x01, 0x20, 0x07, 0x7c, 0x21, 0x01,
      0x0c, 0x01, 0x0b, 0x0b, 0x0b};
  std::array<uint64_t, 4> Answers{
      UINT64_C(7605900683918645917),
      UINT64_C(9082641531226583590),
      UINT64_C(4446454406775736720),
      UINT64_C(9019442596657776185),
  };
  std::vector<WasmEdge::RunMode> Modes{WasmEdge::RunMode::Interpreter};
#ifdef WASMEDGE_USE_LLVM
  Modes.push_back(WasmEdge::RunMode::AOT);
#endif
  for (const auto Mode : Modes) {
    for (const bool Statistics : {false, true}) {
      SCOPED_TRACE(testing::Message() << "mode " << static_cast<unsigned>(Mode)
                                      << ", statistics " << Statistics);
      WasmEdge::Configure Conf;
      Conf.getStatisticsConfigure().setInstructionCounting(Statistics);
      Conf.getStatisticsConfigure().setCostMeasuring(Statistics);
      Conf.getStatisticsConfigure().setTimeMeasuring(Statistics);
      Conf.getRuntimeConfigure().setRunMode(Mode);
      std::filesystem::path Path;
#ifdef WASMEDGE_USE_LLVM
      if (Mode == WasmEdge::RunMode::AOT) {
        Conf.getCompilerConfigure().setInterruptible(true);
        Conf.getCompilerConfigure().setOutputFormat(
            WasmEdge::CompilerConfigure::OutputFormat::Native);
        Path = std::filesystem::temp_directory_path() /
               WasmEdge::u8path("ThreadTest" WASMEDGE_LIB_EXTENSION);
        WasmEdge::Loader::Loader Loader(Conf);
        WasmEdge::Validator::Validator ValidatorEngine(Conf);
        WasmEdge::LLVM::Compiler Compiler(Conf);
        WasmEdge::LLVM::CodeGen CodeGen(Conf);
        ASSERT_TRUE(Compiler.checkConfigure());
        auto Module = *Loader.parseModule(Wasm);
        ASSERT_TRUE(ValidatorEngine.validate(*Module));
        auto Data = Compiler.compile(
            *Module, WasmEdge::LLVM::Compiler::Consumer::CodeGen);
        ASSERT_TRUE(Data);
        ASSERT_TRUE(CodeGen.codegen(Wasm, std::move(*Data), Path));
      }
#endif
      WasmEdge::VM::VM VM(Conf);
      if (Mode == WasmEdge::RunMode::AOT) {
        ASSERT_TRUE(VM.loadWasm(Path));
      } else {
        ASSERT_TRUE(VM.loadWasm(Wasm));
      }
      ASSERT_TRUE(VM.validate());
      ASSERT_TRUE(VM.instantiate());
      std::array<WasmEdge::Async<WasmEdge::Expect<std::vector<
                     std::pair<WasmEdge::ValVariant, WasmEdge::ValType>>>>,
                 4>
          AsyncResults;
      for (uint64_t Index = 0; Index < Answers.size(); ++Index) {
        AsyncResults[Index] =
            VM.asyncExecute("mt19937",
                            std::initializer_list<WasmEdge::ValVariant>{
                                UINT32_C(2504) * static_cast<uint32_t>(Index),
                                UINT64_C(5489), UINT64_C(100000) + Index},
                            {WasmEdge::ValType(WasmEdge::TypeCode::I32),
                             WasmEdge::ValType(WasmEdge::TypeCode::I64),
                             WasmEdge::ValType(WasmEdge::TypeCode::I64)});
      }
      for (uint64_t Index = 0; Index < Answers.size(); ++Index) {
        auto Result = AsyncResults[Index].get();
        ASSERT_TRUE(Result);
        ASSERT_EQ((*Result)[0].second.getCode(), WasmEdge::TypeCode::I64);
        EXPECT_EQ((*Result)[0].first.get<uint64_t>(), Answers[Index]);
      }
      if (Mode == WasmEdge::RunMode::AOT) {
        VM.cleanup();
        EXPECT_NO_THROW(std::filesystem::remove(Path));
      }
    }
  }
}

#if !WASMEDGE_OS_WINDOWS
// A trap leaves the alternate signal stack state of the thread unchanged,
// whatever the memory of the fault handler held before.
TEST(ThreadTest, FaultHandler) {
  alignas(WasmEdge::Fault) std::array<unsigned char, sizeof(WasmEdge::Fault)>
      Storage;
  Storage.fill(0xff);
  auto *FaultHandler = new (Storage.data()) WasmEdge::Fault;
  const uint32_t Code = PREPARE_FAULT(*FaultHandler);
  if (Code == 0) {
    WasmEdge::Fault::emitFault(WasmEdge::ErrCode::Value::Unreachable);
  }
  FaultHandler->~Fault();
  EXPECT_EQ(Code, static_cast<uint32_t>(WasmEdge::ErrCode::Value::Unreachable));
  stack_t Stack;
  ASSERT_EQ(sigaltstack(nullptr, &Stack), 0);
  EXPECT_EQ(Stack.ss_flags & SS_ONSTACK, 0);
}
#endif

TEST(ThreadTest, AtomicWaitNotifyFifo) {
  // Test per-address FIFO waiter queues and notification semantics.
  //
  //   1.  FIFO ordering with two waiters.
  //   2.  FIFO ordering with three waiters.
  //   3.  Multiple notification counts (0, 2, > remaining).
  //   4.  Back-to-back notifications with one and two waiters.
  //   5.  Already-notified waiter at the head is skipped and detached.
  //   6.  Independent memory addresses keep separate FIFO queues.
  //   7.  Timeout and cancellation clean up waiter queues.

  // (module
  //   (import "env" "memory" (memory 1 1 shared))
  //   (func (export "notify") (param i32 i32) (result i32)
  //     (memory.atomic.notify (local.get 0) (local.get 1)))
  //   (func (export "wait32") (param i32 i32 i64) (result i32)
  //     (memory.atomic.wait32 (local.get 0) (local.get 1) (local.get 2))))
  const std::array<WasmEdge::Byte, 95> Wasm{
      0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0e, 0x02, 0x60,
      0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x60, 0x03, 0x7f, 0x7f, 0x7e, 0x01, 0x7f,
      0x02, 0x10, 0x01, 0x03, 0x65, 0x6e, 0x76, 0x06, 0x6d, 0x65, 0x6d, 0x6f,
      0x72, 0x79, 0x02, 0x03, 0x01, 0x01, 0x03, 0x03, 0x02, 0x00, 0x01, 0x07,
      0x13, 0x02, 0x06, 0x6e, 0x6f, 0x74, 0x69, 0x66, 0x79, 0x00, 0x00, 0x06,
      0x77, 0x61, 0x69, 0x74, 0x33, 0x32, 0x00, 0x01, 0x0a, 0x19, 0x02, 0x0a,
      0x00, 0x20, 0x00, 0x20, 0x01, 0xfe, 0x00, 0x02, 0x00, 0x0b, 0x0c, 0x00,
      0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x01, 0x02, 0x00, 0x0b,
  };
  const auto kWaitLimit = std::chrono::seconds(5);
  const std::array<WasmEdge::ValType, 2> NotifyTypes{
      WasmEdge::ValType(WasmEdge::TypeCode::I32),
      WasmEdge::ValType(WasmEdge::TypeCode::I32)};
  const std::array<WasmEdge::ValType, 3> WaitTypes{
      WasmEdge::ValType(WasmEdge::TypeCode::I32),
      WasmEdge::ValType(WasmEdge::TypeCode::I32),
      WasmEdge::ValType(WasmEdge::TypeCode::I64)};

  WasmEdge::Runtime::Instance::ModuleInstance Env("env");
  ASSERT_TRUE(Env.addHostMemory(
      "memory",
      std::make_unique<WasmEdge::Runtime::Instance::MemoryInstance>(
          WasmEdge::AST::MemoryType(WasmEdge::AST::Limit(1, 1, false, true)))));
  auto *MemInst = Env.findMemoryExports("memory");
  ASSERT_NE(MemInst, nullptr);

  auto MakeVM = [&]() {
    WasmEdge::Configure Conf;
    Conf.addProposal(WasmEdge::Proposal::Threads);
    auto VM = std::make_unique<WasmEdge::VM::VM>(Conf);
    EXPECT_TRUE(VM->registerModule(Env));
    EXPECT_TRUE(VM->loadWasm(Wasm));
    EXPECT_TRUE(VM->validate());
    EXPECT_TRUE(VM->instantiate());
    return VM;
  };
  auto Notify = [&](WasmEdge::VM::VM &VM, uint32_t Addr, uint32_t Count) {
    auto Res = VM.execute(
        "notify", std::initializer_list<WasmEdge::ValVariant>{Addr, Count},
        NotifyTypes);
    EXPECT_TRUE(Res);
    return Res ? (*Res)[0].first.get<uint32_t>() : UINT32_MAX;
  };
  auto WaiterCount = [&](uint64_t Addr) {
    std::unique_lock<std::mutex> Locker(MemInst->getWaiterMapMutex());
    auto It = MemInst->getWaiterMap().find(Addr);
    return It == MemInst->getWaiterMap().end() ? size_t{0} : It->second.size();
  };
  auto WaitForWaiterCount = [&](uint64_t Addr, size_t Expected) {
    const auto Deadline = std::chrono::steady_clock::now() + kWaitLimit;
    while (WaiterCount(Addr) != Expected) {
      ASSERT_LT(std::chrono::steady_clock::now(), Deadline);
      std::this_thread::yield();
    }
  };
  auto CheckClean = [&]() {
    std::unique_lock<std::mutex> Locker(MemInst->getWaiterMapMutex());
    EXPECT_TRUE(MemInst->getWaiterMap().empty());
    EXPECT_TRUE(MemInst->getDrainingWaiters().empty());
  };
  auto StartWait = [&](WasmEdge::VM::VM &VM, uint32_t Addr,
                       uint64_t TimeoutNs = UINT64_C(5000000000)) {
    return VM.asyncExecute("wait32",
                           std::initializer_list<WasmEdge::ValVariant>{
                               Addr, UINT32_C(0), TimeoutNs},
                           WaitTypes);
  };
  auto ExpectWaitValue = [&](auto &Future, uint32_t Expected) {
    ASSERT_TRUE(Future.waitFor(kWaitLimit));
    auto Res = Future.get();
    ASSERT_TRUE(Res);
    EXPECT_EQ((*Res)[0].first.template get<uint32_t>(), Expected);
  };

  auto Notifier = MakeVM();
  auto VmA = MakeVM();
  auto VmB = MakeVM();
  auto VmC = MakeVM();

  // FIFO ordering with two waiters.
  {
    auto WaitA = StartWait(*VmA, 0);
    WaitForWaiterCount(0, 1);
    auto WaitB = StartWait(*VmB, 0);
    WaitForWaiterCount(0, 2);

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitA, UINT32_C(0));
    EXPECT_EQ(WaiterCount(0), size_t{1});
    EXPECT_FALSE(WaitB.waitFor(std::chrono::milliseconds(0)));

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitB, UINT32_C(0));
    CheckClean();
  }

  // FIFO ordering with three waiters.
  {
    auto WaitA = StartWait(*VmA, 0);
    WaitForWaiterCount(0, 1);
    auto WaitB = StartWait(*VmB, 0);
    WaitForWaiterCount(0, 2);
    auto WaitC = StartWait(*VmC, 0);
    WaitForWaiterCount(0, 3);

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitA, UINT32_C(0));
    EXPECT_EQ(WaiterCount(0), size_t{2});
    EXPECT_FALSE(WaitB.waitFor(std::chrono::milliseconds(0)));
    EXPECT_FALSE(WaitC.waitFor(std::chrono::milliseconds(0)));

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitB, UINT32_C(0));
    EXPECT_EQ(WaiterCount(0), size_t{1});
    EXPECT_FALSE(WaitC.waitFor(std::chrono::milliseconds(0)));

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitC, UINT32_C(0));
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(0));
    CheckClean();
  }

  // Multiple notification counts (0, 2, > remaining).
  {
    auto WaitA = StartWait(*VmA, 0);
    WaitForWaiterCount(0, 1);
    auto WaitB = StartWait(*VmB, 0);
    WaitForWaiterCount(0, 2);
    auto WaitC = StartWait(*VmC, 0);
    WaitForWaiterCount(0, 3);

    EXPECT_EQ(Notify(*Notifier, 0, 0), UINT32_C(0));
    EXPECT_EQ(WaiterCount(0), size_t{3});

    EXPECT_EQ(Notify(*Notifier, 0, 2), UINT32_C(2));
    ExpectWaitValue(WaitA, UINT32_C(0));
    ExpectWaitValue(WaitB, UINT32_C(0));
    EXPECT_EQ(WaiterCount(0), size_t{1});
    EXPECT_FALSE(WaitC.waitFor(std::chrono::milliseconds(0)));

    EXPECT_EQ(Notify(*Notifier, 0, 5), UINT32_C(1));
    ExpectWaitValue(WaitC, UINT32_C(0));
    CheckClean();
  }

  // Back-to-back notifications do not double-count waiters.
  {
    auto WaitA = StartWait(*VmA, 0);
    WaitForWaiterCount(0, 1);
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(0));
    ExpectWaitValue(WaitA, UINT32_C(0));
    CheckClean();

    auto WaitB = StartWait(*VmB, 0);
    WaitForWaiterCount(0, 1);
    auto WaitC = StartWait(*VmC, 0);
    WaitForWaiterCount(0, 2);
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitB, UINT32_C(0));
    ExpectWaitValue(WaitC, UINT32_C(0));
    CheckClean();
  }

  // Already-notified waiter at head is skipped and detached.
  {
    {
      std::unique_lock<std::mutex> Locker(MemInst->getWaiterMapMutex());
      auto &W = MemInst->getWaiterMap()[UINT64_C(8)].emplace_back();
      std::unique_lock<std::mutex> WaiterLocker(W.Mutex);
      W.Notified = true;
    }
    auto WaitA = StartWait(*VmA, 8);
    WaitForWaiterCount(8, 2);
    EXPECT_EQ(Notify(*Notifier, 8, 1), UINT32_C(1));
    ExpectWaitValue(WaitA, UINT32_C(0));
    {
      std::unique_lock<std::mutex> Locker(MemInst->getWaiterMapMutex());
      EXPECT_TRUE(MemInst->getWaiterMap().empty());
      ASSERT_EQ(MemInst->getDrainingWaiters().size(), size_t{1});
      MemInst->getDrainingWaiters().clear();
    }
    CheckClean();
  }

  // Independent memory addresses keep separate FIFO queues.
  {
    auto WaitA = StartWait(*VmA, 0);
    WaitForWaiterCount(0, 1);
    auto WaitB = StartWait(*VmB, 4);
    WaitForWaiterCount(4, 1);
    auto WaitC = StartWait(*VmC, 0);
    WaitForWaiterCount(0, 2);

    EXPECT_EQ(Notify(*Notifier, 4, 1), UINT32_C(1));
    ExpectWaitValue(WaitB, UINT32_C(0));
    EXPECT_EQ(WaiterCount(4), size_t{0});
    EXPECT_EQ(WaiterCount(0), size_t{2});

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitA, UINT32_C(0));
    EXPECT_EQ(WaiterCount(0), size_t{1});

    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(1));
    ExpectWaitValue(WaitC, UINT32_C(0));
    CheckClean();
  }

  // Timeout and cancellation clean up waiter entries.
  {
    auto TimedOut = StartWait(*VmA, 0, UINT64_C(1000000));
    ExpectWaitValue(TimedOut, UINT32_C(2));
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(0));
    CheckClean();

    auto Cancelled = StartWait(*VmB, 0);
    WaitForWaiterCount(0, 1);
    Cancelled.cancel();
    ASSERT_TRUE(Cancelled.waitFor(kWaitLimit));
    auto Res = Cancelled.get();
    ASSERT_FALSE(Res);
    EXPECT_EQ(Res.error(), WasmEdge::ErrCode::Value::Interrupted);
    EXPECT_EQ(Notify(*Notifier, 0, 1), UINT32_C(0));
    CheckClean();
  }
}

TEST(ThreadTest, AtomicWaitNotifyStress) {
  // Concurrent wait, timeout, and notify across independent addresses.
  const std::array<WasmEdge::Byte, 95> Wasm{
      0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0e, 0x02, 0x60,
      0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x60, 0x03, 0x7f, 0x7f, 0x7e, 0x01, 0x7f,
      0x02, 0x10, 0x01, 0x03, 0x65, 0x6e, 0x76, 0x06, 0x6d, 0x65, 0x6d, 0x6f,
      0x72, 0x79, 0x02, 0x03, 0x01, 0x01, 0x03, 0x03, 0x02, 0x00, 0x01, 0x07,
      0x13, 0x02, 0x06, 0x6e, 0x6f, 0x74, 0x69, 0x66, 0x79, 0x00, 0x00, 0x06,
      0x77, 0x61, 0x69, 0x74, 0x33, 0x32, 0x00, 0x01, 0x0a, 0x19, 0x02, 0x0a,
      0x00, 0x20, 0x00, 0x20, 0x01, 0xfe, 0x00, 0x02, 0x00, 0x0b, 0x0c, 0x00,
      0x20, 0x00, 0x20, 0x01, 0x20, 0x02, 0xfe, 0x01, 0x02, 0x00, 0x0b,
  };
  constexpr int kWaiters = 6;
  constexpr int kIterations = 40;
  constexpr uint32_t kAddresses = 3;
  const std::array<WasmEdge::ValType, 2> NotifyTypes{
      WasmEdge::ValType(WasmEdge::TypeCode::I32),
      WasmEdge::ValType(WasmEdge::TypeCode::I32)};
  const std::array<WasmEdge::ValType, 3> WaitTypes{
      WasmEdge::ValType(WasmEdge::TypeCode::I32),
      WasmEdge::ValType(WasmEdge::TypeCode::I32),
      WasmEdge::ValType(WasmEdge::TypeCode::I64)};

  WasmEdge::Runtime::Instance::ModuleInstance Env("env");
  ASSERT_TRUE(Env.addHostMemory(
      "memory",
      std::make_unique<WasmEdge::Runtime::Instance::MemoryInstance>(
          WasmEdge::AST::MemoryType(WasmEdge::AST::Limit(1, 1, false, true)))));
  auto *MemInst = Env.findMemoryExports("memory");
  ASSERT_NE(MemInst, nullptr);

  auto MakeVM = [&]() {
    WasmEdge::Configure Conf;
    Conf.addProposal(WasmEdge::Proposal::Threads);
    auto VM = std::make_unique<WasmEdge::VM::VM>(Conf);
    EXPECT_TRUE(VM->registerModule(Env));
    EXPECT_TRUE(VM->loadWasm(Wasm));
    EXPECT_TRUE(VM->validate());
    EXPECT_TRUE(VM->instantiate());
    return VM;
  };

  std::atomic<int> Done{0};
  std::atomic<uint64_t> TotalWoken{0};
  std::atomic<uint64_t> TotalNotifyReturn{0};
  std::vector<std::thread> Threads;
  Threads.reserve(kWaiters + 2);

  for (int W = 0; W < kWaiters; ++W) {
    Threads.emplace_back([&, W]() {
      auto VM = MakeVM();
      for (int I = 0; I < kIterations; ++I) {
        const uint32_t Addr =
            static_cast<uint32_t>((W + I) % kAddresses) * UINT32_C(4);
        auto Res = VM->execute("wait32",
                               std::initializer_list<WasmEdge::ValVariant>{
                                   Addr, UINT32_C(0), UINT64_C(200000)},
                               WaitTypes);
        ASSERT_TRUE(Res);
        const uint32_t Status = (*Res)[0].first.get<uint32_t>();
        EXPECT_TRUE(Status == UINT32_C(0) || Status == UINT32_C(2));
        if (Status == UINT32_C(0)) {
          TotalWoken.fetch_add(1, std::memory_order_relaxed);
        }
      }
      Done.fetch_add(1, std::memory_order_release);
    });
  }

  for (int N = 0; N < 2; ++N) {
    Threads.emplace_back([&, N]() {
      auto VM = MakeVM();
      uint32_t Step = static_cast<uint32_t>(N);
      while (Done.load(std::memory_order_acquire) < kWaiters) {
        const uint32_t Addr = (Step % kAddresses) * UINT32_C(4);
        const uint32_t Count = (Step % 3) + 1;
        auto Res = VM->execute(
            "notify", std::initializer_list<WasmEdge::ValVariant>{Addr, Count},
            NotifyTypes);
        ASSERT_TRUE(Res);
        TotalNotifyReturn.fetch_add((*Res)[0].first.get<uint32_t>(),
                                    std::memory_order_relaxed);
        ++Step;
        std::this_thread::yield();
      }
    });
  }

  for (auto &T : Threads) {
    T.join();
  }
  EXPECT_EQ(TotalNotifyReturn.load(), TotalWoken.load());
  std::unique_lock<std::mutex> Locker(MemInst->getWaiterMapMutex());
  EXPECT_TRUE(MemInst->getWaiterMap().empty());
  EXPECT_TRUE(MemInst->getDrainingWaiters().empty());
}

} // namespace
