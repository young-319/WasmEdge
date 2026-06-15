// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2019-2024 Second State INC

//===-- wasmedge/runtime/instance/global.h - Global Instance definition ---===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the global instance definition in store manager.
///
//===----------------------------------------------------------------------===//
#pragma once

#include "ast/type.h"
#include "gc/allocator.h"

namespace WasmEdge {
namespace Runtime {
namespace Instance {

class GlobalInstance {
public:
  GlobalInstance() = delete;
  GlobalInstance(const AST::GlobalType &GType,
                 ValVariant Val = uint128_t(0U)) noexcept
      : GlobType(GType), Value(Val) {
    assuming(GType.getValType().isNumType() ||
             GType.getValType().isNullableRefType() ||
             !Val.get<RefVariant>().isNull());
  }

  ~GlobalInstance() noexcept {
    if (Allocator) {
      Allocator->removeGlobal(*this);
    }
  }

  // Registered as a GC root by address; a copy/move would leave the new object
  // unregistered (value invisible to the collector) and the destructor's
  // removeGlobal targeting an address the allocator never stored.
  GlobalInstance(const GlobalInstance &) = delete;
  GlobalInstance(GlobalInstance &&) = delete;
  GlobalInstance &operator=(const GlobalInstance &) = delete;
  GlobalInstance &operator=(GlobalInstance &&) = delete;

  /// Register this global with the GC allocator as a scanned root.
  ///
  /// Attach the GC allocator that scans and updates this global's Value.
  /// Idempotent (attach-once), with the same import/cross-executor/host rules
  /// as TableInstance::setAllocator: the first allocator wins, a regularly
  /// instantiated global must not re-register, and a host global gets one only
  /// when imported. Registers via addGlobal(); the instance must stay valid
  /// until the matching removeGlobal().
  void setAllocator(GC::Allocator &A) noexcept {
    if (Allocator != nullptr) {
      return;
    }
    Allocator = &A;
    Allocator->addGlobal(*this);
  }

  /// Getter for global type.
  const AST::GlobalType &getGlobalType() const noexcept { return GlobType; }

  /// Getter for value.
  ValVariant getValue() const noexcept { return Value; }

  /// Setter for value.
  void setValue(const ValVariant &Val) noexcept {
    // The global is a GC root scanned during marking; shade both the
    // overwritten and newly stored reference so a concurrent collection does
    // not miss an object reachable only through this global after the root
    // snapshot (matches the struct/array field write barriers).
    if (Allocator) {
      Allocator->writeBarrier(Value);
      Allocator->writeBarrier(Val);
    }
    Value = Val;
  }

  /// Get a raw, unbarriered pointer to the stored value.
  ///
  /// AOT fast path only: compiled global.get/global.set load and store through
  /// this address directly (see compiler.cpp). Other runtime mutation must use
  /// setValue(), which runs the write barrier. The store here carries no
  /// barrier, so for a reference-typed global the compiled global.set instead
  /// calls the kWriteBarrier intrinsic (proxyWriteBarrier) on the overwritten
  /// and newly stored reference, reproducing setValue()'s shading; that plus
  /// the conservative native-stack scan keeps the direct store sound.
  ValVariant *getAddress() noexcept { return &Value; }

private:
  friend class GC::Allocator;
  /// Detach this global from the allocator during allocator teardown.
  ///
  /// Teardown contract: after setAllocator()/addGlobal(), the allocator may
  /// dereference this instance until a matching removeGlobal() (from the
  /// destructor) or clearAllocator(). The Allocator pointer is read without
  /// synchronization on the destructor and barrier paths, so global and
  /// allocator teardown must be single-threaded w.r.t. each other: either
  /// ~GlobalInstance removes the registration before ~Allocator, or ~Allocator
  /// calls clearAllocator() under its heap lock first.
  void clearAllocator(GC::Allocator &A) noexcept {
    if (Allocator == &A) {
      Allocator = nullptr;
    }
  }

  /// \name Data of global instance.
  /// @{
  GC::Allocator *Allocator = nullptr;
  AST::GlobalType GlobType;
  alignas(16) ValVariant Value;
  /// @}
};

} // namespace Instance
} // namespace Runtime
} // namespace WasmEdge
