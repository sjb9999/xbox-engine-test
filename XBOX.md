# Godot 4.7.1 for Xbox Developer Mode: a test build
For testing on your own console in Developer Mode only; Xbox's store doesn't take games made this way, and this isn't supported by the Godot project.

Based on https://github.com/a-zhirnov/godot-xbox (MIT, commit f4da627), itself Godot 4.7.1 (MIT; licences in LICENSE.txt and COPYRIGHT.txt).
Taken out: its libretro module, app launcher and packaging. Changed: standard A/B/X/Y, no stick dead zone, rumble, Forward+ with Mobile as the
fallback, and LocalState\game.pck replaces the installed one.

This branch also: the rendering thread takes no other tasks and never waits for a busy thread pool, shaders are read from the cache on worker threads,
identical D3D12 pipelines are made once, FSR 2's pipelines are made at the start, transparent-only materials ask for fewer pipelines, and
`rendering/shader_compiler/low_priority_pipelines` (set at run time) makes pipelines asked for meanwhile less urgent. Feature tag: `dedicated_render_thread`.

Build: Actions > xbox > Run workflow. `engine_run` is a finished run's id, to pack again without compiling. Our files: `xbox/`.
Logs on the console: LocalState\uwp_boot.log and crash_trace.log.
