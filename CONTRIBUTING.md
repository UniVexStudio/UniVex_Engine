# Contributing to AfterlightEngine

Thank you for your interest in contributing to the **AfterlightEngine**! This document provides guidelines, coding standards, and procedures for submitting code, issues, and documentation to the project.

---

## 1. Core Principles & Architecture

- **No Third-Party Commercial Engine Names**: By engine policy, do not reference or benchmark proprietary commercial game engines by name in codebase documentation, comments, commit messages, or PRs. Refer to architectural concepts generically (e.g., "current-generation standards", "analytic two-bone IK", "forward+ clustered shading").
- **Strict Module Boundary Discipline**: Keep runtime dependencies cleanly separated. Core modules (`ae_core`, `ae_math`, `ae_memory`, `ae_entity`) must not depend on higher-level systems (`ae_render`, `ae_scene`, `ae_editor`).
- **One Truth per Concept**: Component definitions belong in `Engine/Runtime/Component`. Node definitions and object recipes belong in `Engine/Runtime/Objects`. Do not duplicate component structs across directories.
- **Survey Before Authoring**: Review existing implementations and `docs/ARCHITECTURE_GUIDE.md` before introducing new systems or abstractions.

---

## 2. C++23 Coding Standards

- **Standard**: The entire engine compiles under **C++23** (`cxx_std_23`).
- **Warnings as Errors**: All code must build cleanly with zero warnings (`-Wall -Wextra -Wpedantic` on GCC/Clang, `/W4 /WX` on MSVC).
- **Naming Conventions**:
  - Types and classes end with `AE` (e.g., `TransformComponent`, `PhysicsConstraintSystem`).
  - Public functions and member methods end with `AE` (e.g., `Solve()`, `AddDistanceConstraint()`).
  - Constants use `k` prefix with camelCase and end with `AE` (e.g., `kConstraintEpsilon`, `kMaximumConstraints`).
  - Member variables use trailing underscore `m_name` or `name_`.
- **Safety & Resource Management**:
  - Use `[[nodiscard]]` on all pure queries, validation helpers, factories, and return values that indicate success/failure or mutation codes.
  - Mark functions `noexcept` whenever they do not throw or allocate.
  - Prefer value semantics and explicit lifecycle owners over raw shared pointers or unowned pointers.
  - Never allow raw array buffer overruns; use `std::span` or `std::array` with explicit bounds checking.
  - Ensure all math operations guard against non-finite floats (`NaN`, `Inf`) using `Math::IsFinite()`.

---

## 2b. Rust

The engine's Rust code is one crate, `Engine/Rust/ae_rust`, built into a static library with a plain C ABI that the C++ engine links (the C declarations and the C++ wrappers are in `Engine/Runtime/RustBridge`). Rust is for code that reads bytes from outside (archives, images, network packets): the memory safety is the point, not speed. The rules:

- **Only plain data crosses the boundary.** Integers, pointers and lengths. C++ allocates and owns every buffer, so no allocator is shared. Every function returns a status code (0 is success) and writes its result through an out pointer; a null pointer is refused with a code, never dereferenced.
- **A panic stops the process** (`panic = "abort"`); nothing unwinds through the C++ frames above.
- **Version the interface.** `ae_rust_abi_version()` goes up when a function is removed or changes meaning; the C++ side checks it.
- **Keep the C++ implementation** behind a build flag until Windows and Android are green and the existing tests pass against both implementations with byte-identical output.
- **No crates without a reason**, and none at all fetched at build time: dependencies are vendored (`cargo vendor`), `Cargo.lock` is committed, and each one is listed in `THIRD_PARTY_NOTICES.md`.
- **Toolchain:** the compiler is pinned in `Engine/Rust/ae_rust/rust-toolchain.toml`; targets are `x86_64-unknown-linux-gnu`, `x86_64-pc-windows-gnu`, `aarch64-linux-android` and `x86_64-linux-android` (`rustup target add <target>`). AEBT builds the crate (`cargo build`) before the C++ and links `libae_rust.a`; without a Rust toolchain it builds without Rust and says so, and with `AEBT_REQUIRE_RUST=1` (CI) that is an error.
- Run `cargo test` in `Engine/Rust/ae_rust` for the crate's own tests; the C++ side is tested by `RustBridgeTest` in `AETests`.

---

## 3. Testing Discipline

- **GoogleTest Suite**: Every feature with non-trivial logic must be locked with unit or integration tests in the module's `Tests/` directory (automatically compiled into `AETests` via `Engine/Tests/CoreTests.Build.cs`).
- **Coverage Standard**: Tests must verify:
  1. Default and valid configurations.
  2. Degenerate and invalid configurations (out-of-range, null/invalid handles, infinite/NaN inputs).
  3. Bounded limits and capacity saturation (e.g., `kMaximumConstraints`).
  4. Generation safety and stale handle rejection where generational handles are used.
- Build and run with AEBT: `./aebt build AETests Linux Debug && LIBGL_ALWAYS_SOFTWARE=1 xvfb-run -a ./.aebt/bin/Linux/Debug/AETests`.

---

## 4. Pull Request & Commit Process

1. **Branching**: Create focused feature branches named `feature/<short-description>` or `fix/<short-description>`.
2. **Conventional Commits**: Format commit messages according to Conventional Commits:
   - `feat(subsystem): short description`
   - `fix(subsystem): short description`
   - `docs(subsystem): short description`
   - `test(subsystem): short description`
3. **Checklist Before Submitting**:
   - [ ] Verified against the existing test suite (`./.aebt/bin/Linux/Debug/AETests` and `ae_prism_tests`).
   - [ ] All new tests pass cleanly.
   - [ ] Zero compiler warnings (`AEBT_WERROR=1`).
   - [ ] Filled out all sections of `.github/PULL_REQUEST_TEMPLATE.md`.

---

## 5. Contributor License Agreement (CLA)

Because AfterlightEngine and Afterlight Hub are source-available, submitting a pull request, patch, commit, asset, or other contribution ("Contribution") to Westward Studio means you agree to the following terms:

- **Ownership**: You keep copyright ownership of your original Contribution.
- **Copyright license**: You grant Westward Studio a perpetual, worldwide, non-exclusive, irrevocable, royalty-free, transferable, and sublicensable license to reproduce, modify, prepare derivative works of, publicly display, publicly perform, distribute, and relicense your Contribution (in whole or in part) under the [AfterlightEngine & Hub EULA](LICENSE) and any future license terms adopted by Westward Studio.
- **Patent license**: You grant Westward Studio and recipients of AfterlightEngine software a perpetual, worldwide, non-exclusive, irrevocable, royalty-free patent license to make, use, sell, offer to sell, import, and otherwise transfer your Contribution, covering only the patent claims you control that are necessarily infringed by your Contribution alone or in combination with the project.
- **Right to submit**: You represent that the Contribution is your original work (or that you have permission from your employer or copyright holder to submit it under these terms) and that, to your knowledge, it does not infringe third-party intellectual property rights.
- **No warranty**: Unless required by applicable law or agreed to in writing, your Contribution is provided "as is", without warranties or conditions of any kind.
