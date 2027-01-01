// Intentionally empty translation unit.
//
// Its only purpose is to produce an empty default-manifest.o that we place
// ahead of the toolchain's own copy on the search path (see build.ps1's -B
// flag). WinLibs' GCC auto-links a default-manifest.o into every non-shared
// binary (for UTF-8 codepage support), which conflicts with our custom
// RT_MANIFEST resource in res/resources.rc ("multiple non-default manifests"
// link error). Overriding it with an empty object removes that conflict while
// keeping our manifest (Common Controls v6 + per-monitor DPI) as the only one.
