// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2019-2024 Second State INC

//===-- wasmedge/aot/version.h - version definition -----------------------===//
//
// Part of the WasmEdge Project.
//
//===----------------------------------------------------------------------===//
///
/// \file
/// This file contains the binary version signature of WasmEdge.
///
//===----------------------------------------------------------------------===//
#pragma once

#include <cstdint>

namespace WasmEdge {
namespace AOT {

// Bump on any AOT artifact ABI change so an older runtime rejects a newer
// artifact instead of mis-reading it. v3 added the kWriteBarrier entry to
// Executable::Intrinsics; a v2 runtime's shorter table would be indexed past on
// a kWriteBarrier dispatch.
static inline constexpr const uint32_t kBinaryVersion [[maybe_unused]] = 3;

} // namespace AOT
} // namespace WasmEdge
