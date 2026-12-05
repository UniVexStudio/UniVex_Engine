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

/// PoseDrive's C functions (`pd_*`) come from this crate; naming it here links it into the static library.
#[cfg(feature = "posedrive")]
extern crate posedrive_core;

/// The version of this C interface. It goes up when a function is removed or changes meaning.
pub const ABI_VERSION: u32 = 1;

/// The function finished.
pub const AE_RUST_OK: i32 = 0;
/// An out pointer was null.
pub const AE_RUST_ERR_NULL_OUT: i32 = -1;
/// The data pointer was null although a length above zero was given.
pub const AE_RUST_ERR_NULL_DATA: i32 = -2;
/// The input buffer was truncated or failed format/checksum validation.
pub const AE_RUST_ERR_INVALID_FORMAT: i32 = -3;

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

/// Parses a 24-byte `"AEPK"` archive header safely.
///
/// # Safety
/// `data` must point at `len` readable bytes; `out_version`, `out_entry_count`, `out_toc_offset` must be writable.
#[no_mangle]
pub unsafe extern "C" fn ae_rust_parse_aepak_header(
    data: *const u8,
    len: usize,
    out_version: *mut u32,
    out_entry_count: *mut u32,
    out_toc_offset: *mut u64,
) -> i32 {
    if out_version.is_null() || out_entry_count.is_null() || out_toc_offset.is_null() {
        return AE_RUST_ERR_NULL_OUT;
    }
    let bytes = match unsafe { borrow(data, len) } {
        Ok(b) => b,
        Err(c) => return c,
    };
    if bytes.len() < 24 || &bytes[0..4] != b"AEPK" {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let version = u32::from_le_bytes([bytes[4], bytes[5], bytes[6], bytes[7]]);
    let entry_count = u32::from_le_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
    let toc_offset = u64::from_le_bytes([
        bytes[16], bytes[17], bytes[18], bytes[19], bytes[20], bytes[21], bytes[22], bytes[23],
    ]);
    if version == 0 || toc_offset < 24 {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    unsafe {
        out_version.write(version);
        out_entry_count.write(entry_count);
        out_toc_offset.write(toc_offset);
    }
    AE_RUST_OK
}

/// Parses a PNG signature + IHDR chunk (first 26 bytes) safely.
///
/// # Safety
/// `data` must point at `len` readable bytes; out pointers must be writable.
#[no_mangle]
pub unsafe extern "C" fn ae_rust_parse_png_header(
    data: *const u8,
    len: usize,
    out_width: *mut u32,
    out_height: *mut u32,
    out_bit_depth: *mut u8,
    out_color_type: *mut u8,
) -> i32 {
    if out_width.is_null() || out_height.is_null() || out_bit_depth.is_null() || out_color_type.is_null() {
        return AE_RUST_ERR_NULL_OUT;
    }
    let bytes = match unsafe { borrow(data, len) } {
        Ok(b) => b,
        Err(c) => return c,
    };
    const PNG_SIG: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
    if bytes.len() < 26 || bytes[0..8] != PNG_SIG {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let ihdr_len = u32::from_be_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
    if ihdr_len != 13 || &bytes[12..16] != b"IHDR" {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let width = u32::from_be_bytes([bytes[16], bytes[17], bytes[18], bytes[19]]);
    let height = u32::from_be_bytes([bytes[20], bytes[21], bytes[22], bytes[23]]);
    if width == 0 || height == 0 {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    unsafe {
        out_width.write(width);
        out_height.write(height);
        out_bit_depth.write(bytes[24]);
        out_color_type.write(bytes[25]);
    }
    AE_RUST_OK
}

/// Validates a 512-byte ustar tar header checksum and parses its octal file size safely.
///
/// # Safety
/// `data` must point at `len` readable bytes; `out_size_bytes` must be writable.
#[no_mangle]
pub unsafe extern "C" fn ae_rust_parse_tar_header(
    data: *const u8,
    len: usize,
    out_size_bytes: *mut u64,
) -> i32 {
    if out_size_bytes.is_null() {
        return AE_RUST_ERR_NULL_OUT;
    }
    let bytes = match unsafe { borrow(data, len) } {
        Ok(b) => b,
        Err(c) => return c,
    };
    if bytes.len() < 512 {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let mut stored: u32 = 0;
    let mut has_digit = false;
    for &b in &bytes[148..156] {
        if b == 0 || b == b' ' {
            if has_digit {
                break;
            }
            continue;
        }
        if !(b'0'..=b'7').contains(&b) {
            return AE_RUST_ERR_INVALID_FORMAT;
        }
        has_digit = true;
        stored = stored.wrapping_mul(8).wrapping_add(u32::from(b - b'0'));
    }
    if !has_digit {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let mut unsigned_sum: u32 = 0;
    for (idx, &b) in bytes[0..512].iter().enumerate() {
        let v = if (148..156).contains(&idx) { b' ' } else { b };
        unsigned_sum = unsigned_sum.wrapping_add(u32::from(v));
    }
    if unsigned_sum != stored {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let mut size: u64 = 0;
    for &b in &bytes[124..136] {
        if b == 0 || b == b' ' {
            continue;
        }
        if !(b'0'..=b'7').contains(&b) {
            return AE_RUST_ERR_INVALID_FORMAT;
        }
        size = match size.checked_mul(8).and_then(|v| v.checked_add(u64::from(b - b'0'))) {
            Some(v) => v,
            None => return AE_RUST_ERR_INVALID_FORMAT,
        };
    }
    unsafe { out_size_bytes.write(size) };
    AE_RUST_OK
}

/// Parses a 12-byte `"AENP"` network packet header safely.
///
/// # Safety
/// `data` must point at `len` readable bytes; out pointers must be writable.
#[no_mangle]
pub unsafe extern "C" fn ae_rust_parse_net_packet_header(
    data: *const u8,
    len: usize,
    out_sequence: *mut u32,
    out_ack: *mut u32,
    out_channel: *mut u8,
) -> i32 {
    if out_sequence.is_null() || out_ack.is_null() || out_channel.is_null() {
        return AE_RUST_ERR_NULL_OUT;
    }
    let bytes = match unsafe { borrow(data, len) } {
        Ok(b) => b,
        Err(c) => return c,
    };
    if bytes.len() < 12 || &bytes[0..4] != b"AENP" {
        return AE_RUST_ERR_INVALID_FORMAT;
    }
    let seq = u32::from_le_bytes([bytes[4], bytes[5], bytes[6], bytes[7]]);
    let ack = u32::from_le_bytes([bytes[8], bytes[9], bytes[10], bytes[11]]);
    let ch = if bytes.len() >= 13 { bytes[12] } else { 0 };
    unsafe {
        out_sequence.write(seq);
        out_ack.write(ack);
        out_channel.write(ch);
    }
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

    #[test]
    fn untrusted_header_parsers_validate_and_decode() {
        let mut ver = 0u32;
        let mut cnt = 0u32;
        let mut toc = 0u64;
        let mut aepak = [0u8; 24];
        aepak[0..4].copy_from_slice(b"AEPK");
        aepak[4..8].copy_from_slice(&1u32.to_le_bytes());
        aepak[8..12].copy_from_slice(&7u32.to_le_bytes());
        aepak[16..24].copy_from_slice(&128u64.to_le_bytes());
        assert_eq!(
            unsafe { ae_rust_parse_aepak_header(aepak.as_ptr(), aepak.len(), &mut ver, &mut cnt, &mut toc) },
            AE_RUST_OK
        );
        assert_eq!((ver, cnt, toc), (1, 7, 128));
        assert_eq!(
            unsafe { ae_rust_parse_aepak_header(aepak.as_ptr(), 10, &mut ver, &mut cnt, &mut toc) },
            AE_RUST_ERR_INVALID_FORMAT
        );
    }
}
