// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! PoseDrive's Rust core: pose feature extraction and the cooked pose-database image.
//!
//! The crate follows the engine's Rust rules (`CONTRIBUTING.md`, section "Rust"): only plain data crosses the C ABI, C++
//! allocates and owns every buffer, every function returns a status code and refuses a null or misaligned pointer, and
//! the crate is `no_std` with no dependency. It is built into the engine's single Rust static library through the
//! `posedrive` feature of `ae_rust`, so no second Rust runtime is linked and the panic handler lives in one place.
//!
//! Parallelism is not done here: the kernels are single-threaded over caller-owned buffers, and the engine's own
//! scheduler decides how many run at once.
#![cfg_attr(not(test), no_std)]
#![deny(unsafe_op_in_unsafe_fn)]

pub mod database;
pub mod extract;
pub mod ffi;
pub mod math;
pub mod quant;
pub mod search;

/// The version of this C interface. It goes up when a function is removed or changes meaning (2: database format 2 with a search index, and the search functions).
pub const ABI_VERSION: u32 = 3;

/// The function finished.
pub const PD_OK: i32 = 0;
/// A required pointer was null.
pub const PD_ERR_NULL: i32 = -1;
/// A count, enum value, index or range was not acceptable.
pub const PD_ERR_BAD_ARG: i32 = -2;
/// The output buffer is too small.
pub const PD_ERR_CAPACITY: i32 = -3;
/// A database image failed validation (shape, offsets, checksum or content).
pub const PD_ERR_INVALID_FORMAT: i32 = -4;
/// An input contained a NaN or an infinity.
pub const PD_ERR_NON_FINITE: i32 = -5;
/// A pointer was not aligned for its element type.
pub const PD_ERR_MISALIGNED: i32 = -6;
/// A size does not fit the platform.
pub const PD_ERR_LIMIT: i32 = -7;
