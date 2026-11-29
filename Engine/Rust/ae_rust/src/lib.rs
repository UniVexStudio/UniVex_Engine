// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! AfterlightEngine's Rust code.
//!
//! This crate is a static library with a plain C ABI that the C++ engine links. The rules every function here follows:
//!
//!  * only plain data crosses the boundary (integers, pointers and lengths); C++ allocates and owns every buffer, so no
//!    allocator is shared and nothing is freed on the wrong side;
//!  * every function returns a status code (`0` is success) and writes its result through an out pointer;
//!  * a null pointer, or a pointer with a length it cannot hold, is refused with a status code, never dereferenced;
//!  * a panic stops the process (`panic = "abort"`), so no unwinding reaches the C++ frames above;
//!  * the crate is `no_std` and needs no system library beyond the C runtime's `abort`.
//!
//! `ae_rust_abi_version` tells the C++ side which version of this interface it linked.
#![cfg_attr(not(test), no_std)]
#![deny(unsafe_op_in_unsafe_fn)]

/// The version of this C interface. It goes up when a function is removed or changes meaning.
pub const ABI_VERSION: u32 = 1;

/// The function finished.
pub const AE_RUST_OK: i32 = 0;
/// An out pointer was null.
pub const AE_RUST_ERR_NULL_OUT: i32 = -1;
/// The data pointer was null although a length above zero was given.
pub const AE_RUST_ERR_NULL_DATA: i32 = -2;

#[cfg(not(test))]
#[panic_handler]
fn on_panic(_info: &core::panic::PanicInfo) -> ! {
    extern "C" {
        fn abort() -> !;
    }
    // SAFETY: `abort` is the C runtime's, takes no arguments and never returns.
    unsafe { abort() }
}

/// `compiler_builtins`, which ships with the toolchain, still names the unwinding personality routine; the crate never
/// unwinds (`panic = "abort"`), so an empty one satisfies the linker of the C++ program this library is linked into.
#[cfg(not(test))]
#[no_mangle]
pub extern "C" fn rust_eh_personality() {}

/// The version of the C interface this library implements (see [`ABI_VERSION`]).
#[no_mangle]
pub extern "C" fn ae_rust_abi_version() -> u32 {
    ABI_VERSION
}

/// Borrows the caller's buffer as a slice, or says why it cannot.
///
/// # Safety
/// When `len` is above zero, `data` must point at `len` readable bytes that stay valid and unchanged for `'a`.
unsafe fn borrow<'a>(data: *const u8, len: usize) -> Result<&'a [u8], i32> {
    if len == 0 {
        return Ok(&[]);
    }
    if data.is_null() {
        return Err(AE_RUST_ERR_NULL_DATA);
    }
    // SAFETY: the caller promised `len` readable bytes at `data`, and `data` is not null.
    Ok(unsafe { core::slice::from_raw_parts(data, len) })
}

/// Adds up every byte of `data` (a `u64`, so it cannot overflow below 2^56 bytes).
///
/// # Safety
/// `data` must point at `len` readable bytes (it may be null when `len` is zero) and `out` at a writable `u64`.
#[no_mangle]
pub unsafe extern "C" fn ae_rust_sum_bytes(data: *const u8, len: usize, out: *mut u64) -> i32 {
    if out.is_null() {
        return AE_RUST_ERR_NULL_OUT;
    }
    // SAFETY: forwarded from this function's own contract.
    let bytes = match unsafe { borrow(data, len) } {
        Ok(bytes) => bytes,
        Err(code) => return code,
    };
    let mut sum: u64 = 0;
    for &byte in bytes {
        sum = sum.wrapping_add(u64::from(byte));
    }
    // SAFETY: `out` is not null and the caller promised it is writable.
    unsafe { out.write(sum) };
    AE_RUST_OK
}

/// The FNV-1a 64-bit hash of `data`.
///
/// # Safety
/// `data` must point at `len` readable bytes (it may be null when `len` is zero) and `out` at a writable `u64`.
#[no_mangle]
pub unsafe extern "C" fn ae_rust_fnv1a64(data: *const u8, len: usize, out: *mut u64) -> i32 {
    if out.is_null() {
        return AE_RUST_ERR_NULL_OUT;
    }
    // SAFETY: forwarded from this function's own contract.
    let bytes = match unsafe { borrow(data, len) } {
        Ok(bytes) => bytes,
        Err(code) => return code,
    };
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
    for &byte in bytes {
        hash ^= u64::from(byte);
        hash = hash.wrapping_mul(0x0000_0100_0000_01b3);
    }
    // SAFETY: `out` is not null and the caller promised it is writable.
    unsafe { out.write(hash) };
    AE_RUST_OK
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sum(data: &[u8]) -> u64 {
        let mut out = 0u64;
        assert_eq!(unsafe { ae_rust_sum_bytes(data.as_ptr(), data.len(), &mut out) }, AE_RUST_OK);
        out
    }

    fn fnv(data: &[u8]) -> u64 {
        let mut out = 0u64;
        assert_eq!(unsafe { ae_rust_fnv1a64(data.as_ptr(), data.len(), &mut out) }, AE_RUST_OK);
        out
    }

    #[test]
    fn the_abi_version_is_one() {
        assert_eq!(ae_rust_abi_version(), 1);
    }

    #[test]
    fn a_sum_adds_every_byte() {
        assert_eq!(sum(&[]), 0);
        assert_eq!(sum(&[1, 2, 3]), 6);
        assert_eq!(sum(&[255; 1000]), 255_000);
    }

    #[test]
    fn fnv1a_matches_the_published_values() {
        assert_eq!(fnv(b""), 0xcbf2_9ce4_8422_2325);
        assert_eq!(fnv(b"a"), 0xaf63_dc4c_8601_ec8c);
        assert_eq!(fnv(b"hello"), 0xa430_d846_80aa_bd0b);
    }

    #[test]
    fn null_pointers_are_refused_not_dereferenced() {
        let mut out = 7u64;
        assert_eq!(unsafe { ae_rust_sum_bytes(core::ptr::null(), 5, &mut out) }, AE_RUST_ERR_NULL_DATA);
        assert_eq!(out, 7, "nothing was written");
        assert_eq!(unsafe { ae_rust_sum_bytes([1u8].as_ptr(), 1, core::ptr::null_mut()) }, AE_RUST_ERR_NULL_OUT);
        assert_eq!(unsafe { ae_rust_fnv1a64(core::ptr::null(), 5, &mut out) }, AE_RUST_ERR_NULL_DATA);
        assert_eq!(unsafe { ae_rust_fnv1a64(core::ptr::null(), 0, &mut out) }, AE_RUST_OK, "an empty buffer may have a null pointer");
        assert_eq!(out, 0xcbf2_9ce4_8422_2325);
    }
}
