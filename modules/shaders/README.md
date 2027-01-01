# Shaders at run time

For tools and for changing shaders while the program runs. Programs that only use shaders from the build do not need
this module. It loads `dxcompiler.dll`, which
`dazzle_deploy(<target> COMPILER)` puts beside the program.

- `compile_shader()` turns HLSL into a `Shader`. A mistake is logged with its file and line.
- `inspect_shader()` tells what a shader expects.
- `ShaderWatcher` says which files changed. Compile those again and hand them to `Device::reload()`, which keeps the
  old pipeline if the new one is broken.
