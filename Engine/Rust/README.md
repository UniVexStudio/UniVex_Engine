# Rust in AfterlightEngine

`ae_rust` is the engine's Rust code: a `no_std` static library with a plain C ABI (`libae_rust.a`) that the C++ engine links.
AEBT builds it with `cargo` before the C++ (`Engine/Tools/AEBT/aebt.py`, `ensure_rust`) and the C++ side lives in
`Engine/Runtime/RustBridge` (`ae_rust_c_abi.h` has the C declarations, `ae_rust.h` the C++ wrappers).

What it is for: code that reads bytes from outside (archives, images, network packets), where memory safety is the point.
What it is not for: the UI, the renderer, the editor, the Blueprint VM or physics.

| What | Where |
| --- | --- |
| The crate | `Engine/Rust/ae_rust` (`src/lib.rs`, `Cargo.toml`, `rust-toolchain.toml`) |
| The build step | `ensure_rust` in `Engine/Tools/AEBT/aebt.py`; output in `.aebt/rust/<platform>`, installed as `.aebt/tp_lib/<platform>/libae_rust.a` |
| The C++ side and its tests | `Engine/Runtime/RustBridge` (`RustBridgeTest` in `AETests`) |
| The rules | `CONTRIBUTING.md`, section "Rust" |

## Building

```
rustup target add x86_64-unknown-linux-gnu          # Linux
rustup target add x86_64-pc-windows-gnu             # Windows (MinGW)
rustup target add aarch64-linux-android x86_64-linux-android   # Android
./aebt build AETests Linux Debug                    # builds the crate, then the C++
AEBT_REQUIRE_RUST=1 ./aebt build AETests Linux Debug   # fail instead of building without Rust (CI does this)
cd Engine/Rust/ae_rust && cargo test                # the crate's own tests
```

Without a Rust toolchain the build goes on without Rust and prints a warning; the C++ that calls the library is then compiled
out (`AE_HAS_RUST` is 0) and `AE::Rust::IsAvailable()` is false.
