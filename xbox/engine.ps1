param([switch]$Quick)
$flags = @(
  "platform=windows", "uwp=yes", "target=template_release", "arch=x86_64",
  "d3d12=yes", "vulkan=no", "opengl3=no", "angle=no", "sdl=no", "xaudio2=yes", "accesskit=no", "winrt=no",
  "use_static_cpp=no", "lto=none", "debug_symbols=no", "linkflags=/MAP",
  "cache_path=.scons_cache", "cache_limit=4",
  "disable_navigation_2d=yes", "disable_navigation_3d=yes", "disable_xr=yes",
  "-j$env:NUMBER_OF_PROCESSORS")
# Parts the game doesn't use: less to compile, less time.
foreach ($m in "camera", "upnp", "webrtc", "openxr", "mono", "mobile_vr", "webxr", "raycast", "mbedtls", "multiplayer", "enet",
    "websocket", "jsonrpc", "gltf", "fbx", "csg", "gridmap", "theora", "interactive_music", "godot_physics_2d", "godot_physics_3d",
    "navigation_2d", "navigation_3d", "lightmapper_rd", "objectdb_profiler", "text_server_adv") { $flags += "module_${m}_enabled=no" }
$flags += "module_text_server_fb_enabled=yes"
if ($Quick) { $flags += @("-k", "bin/obj/platform/windows", "bin/obj/drivers/windows", "bin/obj/drivers/d3d12", "bin/obj/drivers/xaudio2") }
$started = Get-Date
scons @flags
$code = $LASTEXITCODE
"Took {0:N1} minutes" -f ((Get-Date) - $started).TotalMinutes
exit $code
