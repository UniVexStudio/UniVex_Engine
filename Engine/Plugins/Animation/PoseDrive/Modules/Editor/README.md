# PoseDrive Editor module

The editor side of PoseDrive: the nine editors and their viewports, built on PRISM and the engine's editor viewport.

This folder has no `PoseDriveEditor.Build.cs` yet and nothing in it is compiled. The module is added in the phase that
ships the first editor (Pose Database and Pose Search editors, with the editor panel-host seam they need), so that
no empty library is ever built. Until then `Expose/` and `Internal/` only fix where the code will go.

- `Expose/` public headers other modules may include.
- `Internal/` implementation and private headers.
