// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2019-2024 Second State INC

//===-- wasmedge/runtime/instance/table.h - Table Instance definition -----===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the table instance definition in store manager.
///
//===----------------------------------------------------------------------===//
#pragma once

#include "ast/segment.h"
#include "ast/type.h"
#include "common/errcode.h"
#include "common/errinfo.h"
#include "common/spdlog.h"
#include "gc/allocator.h"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>

namespace WasmEdge {
namespace Runtime {
namespace Instance {

class TableInstance {
public:
  TableInstance() = delete;
  TableInstance(const AST::TableType &TType) noexcept
      : TabType(TType),
        Refs(TType.getLimit().getMin(), RefVariant(TType.getRefType())),
        InitValue(RefVariant(TType.getRefType())) {
    // The reference type should be nullable because there is no initial ref.
    // This constructor only handles abstract heap types correctly for null
    // refs. For concrete type indices, the caller should use the two-arg
    // constructor with a properly initialized RefVariant.
    assuming(TType.getRefType().isNullableRefType());
    assuming(TType.getRefType().isAbsHeapType());
  }
  TableInstance(const AST::TableType &TType, const RefVariant &InitVal) noexcept
      : TabType(TType), Refs(TType.getLimit().getMin(), InitVal),
        InitValue(InitVal) {
    // If the reference type is not nullable, the initial reference is required.
    assuming(TType.getRefType().isNullableRefType() || !InitVal.isNull());
  }

  ~TableInstance() noexcept {
    if (Allocator) {
      Allocator->removeTable(*this);
    }
  }

  // Registered as a GC root by address; a copy/move would leave the new object
  // unregistered (refs invisible to the collector) and the destructor's
  // removeTable targeting an address the allocator never stored.
  TableInstance(const TableInstance &) = delete;
  TableInstance(TableInstance &&) = delete;
  TableInstance &operator=(const TableInstance &) = delete;
  TableInstance &operator=(TableInstance &&) = delete;

  // Attach the GC allocator that scans this table's roots and runs its write
  // barriers. Idempotent (attach-once): an imported table is registered with
  // the importing executor's allocator here, but a regularly instantiated table
  // already has one and must not re-register (double-rooting). First allocator
  // wins; a table shared across two executors keeps the first, so the second's
  // refs go unscanned -- the cross-executor GC limitation. Host tables
  // (addHostTable) get an allocator only when imported, which is safe since a
  // host table cannot hold a GC reference before entering an executor.
  void setAllocator(GC::Allocator &A) noexcept {
    if (Allocator != nullptr) {
      return;
    }
    Allocator = &A;
    Allocator->addTable(*this);
  }

  /// Get size of table.refs
  uint64_t getSize() const noexcept {
    // The table size is bound to the limit in the table type.
    return TabType.getLimit().getMin();
  }

  /// Getter for table type.
  const AST::TableType &getTableType() const noexcept { return TabType; }

  /// Check whether access is out of bounds.
  bool checkAccessBound(const uint64_t Offset,
                        const uint64_t Length) const noexcept {
    // Due to applying the Memory64 proposal, we should avoid the overflow issue
    // of the following code:
    //   return Offset + Length <= Limit;
    const uint64_t Limit = TabType.getLimit().getMin();
    return std::numeric_limits<uint64_t>::max() - Offset >= Length &&
           Offset + Length <= Limit;
  }

  /// Grow table with initialization value.
  bool growTable(const uint64_t Count, const RefVariant &Val) noexcept {
    if (Count == 0) {
      return true;
    }
    uint64_t MaxSizeCaped = getMaxAddress(TabType.getLimit().getAddrType());
    const uint64_t Min = TabType.getLimit().getMin();
    assuming(MaxSizeCaped >= Min);
    if (TabType.getLimit().hasMax()) {
      const uint64_t Max = TabType.getLimit().getMax();
      MaxSizeCaped = std::min(Max, MaxSizeCaped);
    }
    if (Count > MaxSizeCaped - Min) {
      return false;
    }
    // resize() throws bad_alloc/length_error on an over-large request, but
    // growTable is noexcept, so an uncaught throw terminates -- a guest DoS via
    // a huge table.grow on a no-max table (and on 32-bit hosts the uint64 sum
    // could narrow into resize and wrap). Reject past max_size and treat an
    // allocation failure as a failed grow.
    if (Count > Refs.max_size() - Refs.size()) {
      return false;
    }
    // Refs is a GC root set scanned under the allocator's heap lock; resize()
    // may reallocate and free the old buffer, so hold that lock across the
    // resize/fill so a concurrent root scan never iterates freed storage. In-
    // place slot writes keep the buffer stable and need no such serialization.
    std::optional<std::unique_lock<std::mutex>> RootLock;
    if (Allocator) {
      RootLock = Allocator->lockTableRoots();
    }
    // Guard the try/catch so this header also compiles in -fno-exceptions TUs
    // (e.g. lib/llvm, which includes table.h transitively); growTable is not
    // reached from those AOT paths. Test all three feature macros: MSVC sets
    // neither __EXCEPTIONS nor __cpp_exceptions reliably but uses _CPPUNWIND,
    // so guarding on __EXCEPTIONS alone would drop the catch on an
    // exceptions-enabled MSVC build and terminate on a guest large table.grow.
#if defined(__EXCEPTIONS) || defined(__cpp_exceptions) || defined(_CPPUNWIND)
    try {
      Refs.resize(Refs.size() + Count);
    } catch (...) {
      return false;
    }
#else
    Refs.resize(Refs.size() + Count);
#endif
    std::fill_n(Refs.end() - static_cast<std::ptrdiff_t>(Count), Count, Val);
    // The new slots join this table's GC roots after the root snapshot; shade
    // the broadcast reference so a concurrent collection keeps it alive.
    if (Allocator) {
      Allocator->writeBarrier(Val);
    }
    TabType.getLimit().setMin(Min + Count);
    return true;
  }
  bool growTable(const uint64_t Count) noexcept {
    return growTable(Count, InitValue);
  }

  /// Get slice of Refs[Offset : Offset + Length - 1]
  Expect<Span<const RefVariant>> getRefs(const uint64_t Offset,
                                         const uint64_t Length) const noexcept {
    // Check the accessing boundary.
    if (!checkAccessBound(Offset, Length)) {
      spdlog::error(ErrCode::Value::TableOutOfBounds);
      spdlog::error(ErrInfo::InfoBoundary(Offset, Length, getSize()));
      return Unexpect(ErrCode::Value::TableOutOfBounds);
    }
    if (Length == 0) {
      // Empty result (e.g. zero-length table.copy/init read). Return an empty
      // span: forming Refs.data() + Offset on an empty table is well-defined in
      // C++17, but UBSan's pointer-overflow check has flagged such offsets, so
      // skip it.
      return Span<const RefVariant>{};
    }
    return Span<const RefVariant>(Refs).subspan(Offset, Length);
  }

  /// Replace the Refs[Dst :] by Slice.
  Expect<void> setRefs(Span<const RefVariant> Slice,
                       const uint64_t Dst) noexcept {
    const uint64_t Length = static_cast<uint64_t>(Slice.size());
    // Check the accessing boundary.
    if (!checkAccessBound(Dst, Length)) {
      spdlog::error(ErrCode::Value::TableOutOfBounds);
      spdlog::error(ErrInfo::InfoBoundary(Dst, Length, getSize()));
      return Unexpect(ErrCode::Value::TableOutOfBounds);
    }
    if (Length == 0) {
      // Nothing to copy; skip the subspan/address arithmetic below. It is
      // well-defined in C++17 on an empty span, but UBSan's pointer-overflow
      // check has flagged it.
      return {};
    }

    auto Write = Span<RefVariant>(Refs).subspan(Dst, Slice.size());

    // Table slots are GC roots; shade both the overwritten and newly stored
    // references so a concurrent collection does not reclaim a still-reachable
    // object.
    if (Allocator) {
      Allocator->bulkWriteBarrier(Span<const RefVariant>(Write));
      Allocator->bulkWriteBarrier(Slice);
    }

    // Copy the references. Slice may alias this table's storage, so detect a
    // genuine overlap using integer addresses; relational comparison of
    // pointers from potentially distinct arrays would be unspecified behavior.
    const auto WriteAddr = reinterpret_cast<uintptr_t>(Write.data());
    const auto SliceBeginAddr = reinterpret_cast<uintptr_t>(Slice.data());
    const auto SliceEndAddr =
        reinterpret_cast<uintptr_t>(Slice.data() + Slice.size());
    if (WriteAddr == SliceBeginAddr) {
      // Source and destination are the same storage (e.g. table.copy with
      // Dst == Src): data is already in place, and std::copy would violate its
      // non-overlapping precondition. Nothing to do.
    } else if (WriteAddr > SliceBeginAddr && WriteAddr < SliceEndAddr) {
      // Destination starts inside the source range: copy backward so earlier
      // writes do not clobber not-yet-read source elements.
      std::copy_backward(Slice.begin(), Slice.end(), Write.end());
    } else {
      std::copy(Slice.begin(), Slice.end(), Write.begin());
    }
    return {};
  }

  /// Fill the Refs[Offset : Offset + Length - 1] by Val.
  Expect<void> fillRefs(const RefVariant &Val, const uint64_t Offset,
                        const uint64_t Length) noexcept {
    // Check the accessing boundary.
    if (!checkAccessBound(Offset, Length)) {
      spdlog::error(ErrCode::Value::TableOutOfBounds);
      spdlog::error(ErrInfo::InfoBoundary(Offset, Length, getSize()));
      return Unexpect(ErrCode::Value::TableOutOfBounds);
    }
    if (Length == 0) {
      // No slots to fill; skip the fill_n below. Forming Refs.begin() + Offset
      // is well-defined in C++17, but UBSan's pointer-overflow check has
      // flagged such offsets.
      return {};
    }

    // Table slots are GC roots; shade the overwritten range and the fill value
    // so a concurrent collection does not miss a still-reachable object.
    if (Allocator) {
      Allocator->bulkWriteBarrier(
          Span<const RefVariant>(Refs).subspan(Offset, Length));
      Allocator->writeBarrier(Val);
    }

    // Fill the references.
    std::fill_n(Refs.begin() + static_cast<std::ptrdiff_t>(Offset), Length,
                Val);
    return {};
  }

  /// Get the elem address.
  Expect<RefVariant> getRefAddr(const uint64_t Idx) const noexcept {
    if (Idx >= Refs.size()) {
      spdlog::error(ErrCode::Value::TableOutOfBounds);
      spdlog::error(ErrInfo::InfoBoundary(Idx, 1, getSize()));
      return Unexpect(ErrCode::Value::TableOutOfBounds);
    }
    return Refs[Idx];
  }

  /// Set the elem address.
  Expect<void> setRefAddr(const uint64_t Idx, const RefVariant &Val) noexcept {
    if (Idx >= Refs.size()) {
      spdlog::error(ErrCode::Value::TableOutOfBounds);
      spdlog::error(ErrInfo::InfoBoundary(Idx, 1, getSize()));
      return Unexpect(ErrCode::Value::TableOutOfBounds);
    }
    // Table slots are GC roots; shade both the overwritten and the newly stored
    // reference so a concurrent collection does not miss a reachable object.
    if (Allocator) {
      Allocator->writeBarrier(Refs[Idx]);
      Allocator->writeBarrier(Val);
    }
    Refs[Idx] = Val;
    return {};
  }

private:
  friend class GC::Allocator;
  /// Detach this table from the allocator during allocator teardown.
  ///
  /// Teardown contract: after setAllocator()/addTable(), the allocator may
  /// dereference this instance until a matching removeTable() (from the
  /// destructor) or clearAllocator(). The Allocator pointer is read without
  /// synchronization on the destructor and barrier paths, so table and
  /// allocator teardown must be single-threaded w.r.t. each other: either
  /// ~TableInstance removes the registration before ~Allocator, or ~Allocator
  /// calls clearAllocator() under its heap lock first.
  void clearAllocator(GC::Allocator &A) noexcept {
    if (Allocator == &A) {
      Allocator = nullptr;
    }
  }

  /// \name Data of table instance.
  /// @{
  GC::Allocator *Allocator = nullptr;
  AST::TableType TabType;
  std::vector<RefVariant> Refs;
  RefVariant InitValue;
  /// @}
};

} // namespace Instance
} // namespace Runtime
} // namespace WasmEdge
