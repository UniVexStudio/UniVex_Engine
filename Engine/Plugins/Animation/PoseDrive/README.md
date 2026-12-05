# PoseDrive

Animation search and movement intelligence for Afterlight Engine. Plan, audit and roadmap: `Documentation/Audit.md`.

```
PoseDrive/
  plugin.json          identity of the plugin; its presence makes this folder a plugin root (AEBT never gives its
                       files to the "Plugins" module that contains it)
  Config/              data files: posedrive.config.json (search cache, database limits, per-platform tiers)
  Modules/
    Runtime/           PoseDriveRuntime (own AEBT module)       Expose/  Internal/
    Editor/            PoseDriveEditor (added with the first editor)  Expose/  Internal/
  Tests/               GoogleTest files, compiled into AETests through CoreTests.Build.cs
  Documentation/
```

Later phases add `Rust/` (the separate search crate) and `Benchmarks/`.
