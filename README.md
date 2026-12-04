# GuiKit Native Backend (`guikit::native`)

GuiKit's own lightweight native platform windowing (`Win32`, `X11`, `Wayland`, `Emscripten`) and hardware-accelerated **OpenGL ES 3.0 / GL 3.3 Core / WebGL2** 2D vector & GLSL shader backend.

Zero **SDL3**, zero **ThorVG**, and zero **FreeType** dependencies — built directly on `guikit::core` (`IPlatformWindow`, `PlatformWindowBackend`, `ICanvas`) and `guikit::text` (defaulting to the zero-dependency `keel::font` TrueType/OpenType rasterizer, with optional FreeType support).

## SAST Tools

[![PVS-Studio](https://img.shields.io/badge/PVS--Studio-SAST%20Verified-01a8e5?style=for-the-badge)](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source)

[PVS-Studio](https://pvs-studio.com/pvs-studio/?utm_source=website&utm_medium=github&utm_campaign=open_source) - static code analyzer for Enterprise (C, C++, C#, Go, and Java) and Web (JS and TS) development.

## License

Licensed under **0BSD** (`LICENSE`).
