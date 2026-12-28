extends Node
# Two checks of the engine's bookkeeping while threads load things: "check=layers" and "check=sets" in options.txt,
# one of the elements that go through the light clusters: "check=lamps", one of drawing without ubershaders: "check=programs",
# one of leaving code out of the pipelines: "check=leave", and one of the effects that may be set up at their first use: "check=effects".
# Each looks at the picture that comes out, and prints CHECK lines for the log.

const CELLS := 16
const CELL := 32

var what := ""
var stop := false
var made := [0, 0, 0]

static func asked() -> String:
	var dir := OS.get_user_data_dir().replace("\\", "/")
	var i := dir.find("/LocalState")
	if i < 0:
		return ""
	for word in FileAccess.get_file_as_string(dir.substr(0, i) + "/LocalState/options.txt").strip_edges().split(" ", false):
		if word.begins_with("check="):
			return word.trim_prefix("check=")
	return ""

func _ready() -> void:
	print("CHECK %s: begins" % what)
	if what == "layers":
		await _layers()
	elif what == "lamps":
		await _lamps()
	elif what == "programs":
		await _programs()
	elif what == "leave":
		await _leave()
	elif what == "time":
		await _leave_time()
	elif what == "effects":
		await _effects()
	else:
		await _sets()

func _paint(k: int) -> Color:
	# Plain, bright and far from each other; never black.
	return Color8(40 + (k * 67) % 200, 40 + (k * 151) % 200, 40 + (k * 31) % 200)

func _near(a: Color, b: Color) -> bool:
	return absf(a.r - b.r) < 0.03 and absf(a.g - b.g) < 0.03 and absf(a.b - b.b) < 0.03

# A texture of many layers, made while other threads upload pictures nobody uses yet: does every layer arrive?
# (Each layer goes through whichever upload worker is free, so then they're spread over several.)
const LAYERS := 24
const SIZE := 512
var held := [[], [], []]

func _layers() -> void:
	var wrong := 0
	var seen := 0
	for turn in 20:
		var images: Array[Image] = []
		for k in LAYERS:
			var image := Image.create_empty(SIZE, SIZE, false, Image.FORMAT_RGBA8)
			image.fill(_paint(k + turn * LAYERS))
			images.append(image)
		var threads: Array[Thread] = []
		for k in held.size():
			var t := Thread.new()
			t.start(_uploads.bind(k))
			threads.append(t)
		OS.delay_msec(2 + turn % 5)
		var layered := Texture2DArray.new()
		layered.create_from_images(images)
		for t in threads:
			t.wait_to_finish()
		for k in 4:
			await get_tree().process_frame
		var missing := PackedInt32Array()
		for k in LAYERS:
			var back := layered.get_layer_data(k)
			seen += 1
			for at: Vector2i in [Vector2i(3, 3), Vector2i(SIZE / 2, SIZE / 2), Vector2i(SIZE - 4, SIZE - 4)]:
				if back == null or not _near(back.get_pixelv(at), _paint(k + turn * LAYERS)):
					missing.append(k)
					wrong += 1
					break
		print("CHECK layers: turn %d, layers that didn't arrive: %s" % [turn, missing])
		for k in held.size():
			held[k].clear()
	print("CHECK layers: %s, %d of %d wrong" % ["FAILED" if wrong else "passed", wrong, seen])

func _uploads(k: int) -> void:
	var image := Image.create_empty(SIZE, SIZE, false, Image.FORMAT_RGBA8)
	image.fill(Color.BLACK)
	for n in 40:
		held[k].append(ImageTexture.create_from_image(image))

# Lamps, a decal and a reflection probe on a grey floor: does each change the picture when it's asked for, and none when it isn't?
const SHOWN := "rendering/limits/cluster_builder/shown_elements"

func _lamps() -> void:
	print("CHECK lamps: at the start the setting is %s" % [ProjectSettings.get_setting(SHOWN)])
	var method := RenderingServer.get_current_rendering_method()
	print("CHECK lamps: drawn with %s" % method)
	if method != "forward_plus":
		print("CHECK lamps: FAILED, only Forward+ has clusters")
		return
	var view := SubViewport.new()
	view.size = Vector2i(256, 256)
	view.own_world_3d = true
	view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	add_child(view)
	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.1, 0.1, 0.1)
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	environment.ambient_light_color = Color(0.3, 0.3, 0.3)
	var camera := Camera3D.new()
	camera.environment = environment
	view.add_child(camera)
	camera.look_at_from_position(Vector3(0, 3, 3), Vector3.ZERO)
	var ground := MeshInstance3D.new()
	ground.mesh = PlaneMesh.new()
	(ground.mesh as PlaneMesh).size = Vector2(8, 8)
	var grey := StandardMaterial3D.new()
	grey.albedo_color = Color(0.6, 0.6, 0.6)
	grey.metallic = 0.3
	grey.roughness = 0.3
	ground.material_override = grey
	view.add_child(ground)
	var omni := OmniLight3D.new()
	omni.position = Vector3(0, 2, 0)
	var spot := SpotLight3D.new()
	spot.position = Vector3(0, 3, 0)
	spot.rotation.x = -PI / 2
	spot.spot_angle = 30.0
	spot.light_energy = 3.0
	var red := Image.create_empty(4, 4, false, Image.FORMAT_RGBA8)
	red.fill(Color.RED)
	var decal := Decal.new()
	decal.size = Vector3(3, 2, 3)
	decal.texture_albedo = ImageTexture.create_from_image(red)
	var probe := ReflectionProbe.new()
	probe.size = Vector3(8, 4, 8)
	probe.interior = true
	probe.ambient_mode = ReflectionProbe.AMBIENT_COLOR
	probe.ambient_color = Color(1, 0.6, 0.1)
	probe.ambient_color_energy = 2.0
	var things := [["omni", omni, 1], ["spot", spot, 2], ["decal", decal, 8], ["probe", probe, 16]]
	for thing in things:
		thing[1].visible = false
		view.add_child(thing[1])
	var plain := await _seen(view, 20)
	var rounds := [false, true] if ProjectSettings.has_setting(LEAVE) else [false]
	for leave: bool in rounds:
		if ProjectSettings.has_setting(LEAVE):
			ProjectSettings.set_setting(LEAVE, leave)
		for thing in things:
			thing[1].visible = true
			for shown: int in [0, thing[2], 31 - thing[2], 31]:
				ProjectSettings.set_setting(SHOWN, shown)
				var apart := _apart(await _seen(view, 12), plain)
				var wanted: bool = shown & thing[2] != 0
				if (apart > 1.5) != wanted or (not wanted and apart > 0.1):
					wrong += 1
				print("CHECK lamps: %s%s, setting %d: %.2f from the picture without it" % ["with code left out, " if leave else "", thing[0], shown, apart])
			thing[1].visible = false
	print("CHECK lamps: %s, %d of %d wrong" % ["FAILED" if wrong else "passed", wrong, 16 * rounds.size()])

func _seen(view: SubViewport, frames: int) -> PackedByteArray:
	for k in frames:
		await RenderingServer.frame_post_draw
	var picture := view.get_texture().get_image()
	picture.convert(Image.FORMAT_RGB8)
	return picture.get_data()

func _apart(a: PackedByteArray, b: PackedByteArray) -> float:
	var sum := 0
	for k in a.size():
		sum += absi(a[k] - b[k])
	return float(sum) / a.size()

# Things whose pipelines nobody has asked for yet turn up, with and without "measured only". With it, every picture on the
# way has to be either the one without the thing or the one with it: anything else is a hole, or a pass that disagrees with the others.
const ONLY := "rendering/shader_compiler/measured_only"
const LEAVE := "rendering/shader_compiler/leave_out_unshown_elements"
const FIRST_USE := "rendering/shader_compiler/effects_at_first_use"
const KINDS := {
	"solid": ["", "ALBEDO = vec3(0.8, 0.2, 0.1); ROUGHNESS = 0.4;", ""],
	"waves": ["", "ALBEDO = vec3(0.1, 0.7, 0.2);", "VERTEX.y += 0.3 * sin(VERTEX.x * 6.0);"],
	"glass": ["", "ALBEDO = vec3(0.2, 0.4, 0.9); ALPHA = 0.6;", ""],
	"veil": ["render_mode depth_prepass_alpha;", "ALBEDO = vec3(0.9, 0.8, 0.2); ALPHA = UV.x > 0.5 ? 1.0 : 0.5;", ""],
	"holes": ["render_mode cull_disabled;", "ALBEDO = vec3(0.7, 0.3, 0.8); if (fract(UV.x * 6.0) < 0.4) discard;", ""],
	"crowd": ["", "ALBEDO = vec3(0.3, 0.8, 0.8);", ""],
	"rows": ["", "ALBEDO = vec3(0.9, 0.5, 0.3); METALLIC = 0.5;", ""],
}
var view: SubViewport
var wrong := 0

func _info(which: int) -> int:
	return RenderingServer.get_rendering_info(which as RenderingServer.RenderingInfo) # (By number: older engines don't have the last ones.)

# A new shader each time, so its pipelines are new too.
func _thing(kind: String, paint := "") -> Node3D:
	var shader := Shader.new()
	var parts: Array = KINDS[kind].duplicate()
	if paint != "":
		parts[1] = paint
	shader.code = "shader_type spatial;\n%s\nvoid vertex() { %s }\nvoid fragment() { %s }\n" % [parts[0], parts[2], parts[1]]
	if parts[2] == "":
		shader.code = shader.code.replace("void vertex() {  }", "")
	var material := ShaderMaterial.new()
	material.shader = shader
	var box := BoxMesh.new()
	box.size = Vector3(1.6, 1.0, 1.6) if kind not in ["crowd", "rows"] else Vector3(0.5, 0.5, 0.5)
	box.subdivide_width = 8
	box.material = material
	var node := Node3D.new()
	if kind == "crowd":
		var many := MultiMesh.new()
		many.transform_format = MultiMesh.TRANSFORM_3D
		many.mesh = box
		many.instance_count = 9
		for k in 9:
			many.set_instance_transform(k, Transform3D(Basis(), Vector3(k % 3 - 1, 0.5, k / 3 - 1)))
		var crowd := MultiMeshInstance3D.new()
		crowd.multimesh = many
		node.add_child(crowd)
	else:
		for k in 9 if kind == "rows" else 1:
			var one := MeshInstance3D.new()
			one.mesh = box
			one.position = Vector3(k % 3 - 1, 0.5, k / 3 - 1) if kind == "rows" else Vector3(0, 0.7, 0)
			node.add_child(one)
	node.visible = false
	view.add_child(node)
	return node

func _shades(node: Node3D, on: bool) -> void:
	for part: GeometryInstance3D in node.get_children():
		part.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_ON if on else GeometryInstance3D.SHADOW_CASTING_SETTING_OFF

# Until nothing is being compiled and nothing was left out for a few pictures.
func _settled() -> PackedByteArray:
	var still := 0
	var before := -1
	for k in 300:
		await RenderingServer.frame_post_draw
		var now := _info(12)
		still = still + 1 if now == before and _info(13) == 0 else 0
		before = now
		if still >= (6 if ProjectSettings.has_setting(ONLY) else 60): # (Older engines don't say what's being compiled.)
			return await _seen(view, 1)
	_say(false, "it never settled: %d still being compiled, %d left out in the last picture" % [_info(13), _info(11)])
	return await _seen(view, 1)

func _say(right: bool, text: String) -> void:
	if not right:
		wrong += 1
	print("CHECK %s: %s%s" % [what, "" if right else "WRONG, ", text])

func _compiled() -> int:
	return _info(7) + _info(8) + _info(9)

# A picture of a floor in the sun, for the checks below.
func _stage() -> Environment:
	view = SubViewport.new()
	view.size = Vector2i(256, 256)
	view.own_world_3d = true
	view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	add_child(view)
	var environment := Environment.new()
	environment.background_mode = Environment.BG_COLOR
	environment.background_color = Color(0.1, 0.15, 0.3)
	environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	environment.ambient_light_color = Color(0.4, 0.4, 0.4)
	environment.ssao_enabled = true
	var camera := Camera3D.new()
	camera.environment = environment
	view.add_child(camera)
	camera.look_at_from_position(Vector3(0, 3, 3.5), Vector3.ZERO)
	var ground := MeshInstance3D.new()
	ground.mesh = PlaneMesh.new()
	(ground.mesh as PlaneMesh).size = Vector2(8, 8)
	view.add_child(ground)
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-50, 35, 0)
	sun.shadow_enabled = true
	sun.light_angular_distance = 1.0
	sun.directional_shadow_max_distance = 20.0
	view.add_child(sun)
	return environment

func _programs() -> void:
	var environment := _stage()
	var method := RenderingServer.get_current_rendering_method()
	print("CHECK programs: drawn with %s, the setting is %s" % [method, ProjectSettings.get_setting(ONLY, "not there")])

	# As it always was. The sums are for comparing engines.
	var plain := await _settled()
	print("CHECK programs: picture of nothing %s" % [_sum(plain)])
	var with := {}
	var unshaded := {}
	for kind: String in KINDS:
		var thing := _thing(kind)
		thing.visible = true
		with[kind] = await _settled()
		_shades(thing, false)
		unshaded[kind] = await _settled()
		thing.free()
		print("CHECK programs: picture of %s %s, %.2f from nothing" % [kind, _sum(with[kind]), _apart(with[kind], plain)])
	environment.fog_mode = Environment.FOG_MODE_DEPTH
	environment.fog_enabled = true
	environment.fog_depth_end = 10.0
	var fog := await _settled()
	environment.fog_enabled = false
	environment.fog_mode = Environment.FOG_MODE_EXPONENTIAL
	print("CHECK programs: picture of fog %s" % [_sum(fog)])
	if not ProjectSettings.has_setting(ONLY) or method != "forward_plus":
		print("CHECK programs: FAILED, there's nothing more to check in this engine")
		return
	_say(_info(12) == 0, "%d left out while it's off" % _info(12))

	ProjectSettings.set_setting(ONLY, true)
	await _seen(view, 3)
	_say(_apart(await _settled(), plain) < 0.02, "the picture of nothing is the same with it on")
	var compiled := _compiled()
	for kind: String in KINDS:
		var thing := _thing(kind)
		var skipped := _info(12)
		thing.visible = true
		var seen := {"without": 0, "with": 0, "no shade yet": 0, "part of its shade": 0, "neither": 0}
		var still := 0
		var most := 0
		for k in 300:
			var before := _info(12)
			var picture := await _seen(view, 1)
			var which := "neither"
			if _apart(picture, plain) < 0.02: which = "without"
			elif _apart(picture, with[kind]) < 0.02: which = "with"
			elif _apart(picture, unshaded[kind]) < 0.02: which = "no shade yet"
			if which == "neither":
				# The sun has a shadow map for each distance. A pipeline can arrive between two of them: then part of the shade is there.
				var dots := _dots(picture, with[kind], unshaded[kind], plain)
				if dots["shaded"] > 0 and dots["unshaded"] > 0 and dots["gone"] + dots["other"] < 16:
					which = "part of its shade"
				print("CHECK programs: %s, picture %d, %.2f from with, %.2f from no shade, %.2f from without, %d left out: %s" % [kind, k, _apart(picture, with[kind]), _apart(picture, unshaded[kind]), _apart(picture, plain), _info(12) - before, dots])
			seen[which] += 1
			most = maxi(most, _info(11))
			still = still + 1 if which == "with" and _info(12) == before and _info(13) == 0 else 0
			if still >= 4:
				break
		_say(seen["neither"] == 0 and still >= 4 and _info(12) > skipped and _info(11) == 0, "%s turns up: pictures %s, %d left out in all, %d at most in one" % [kind, seen, _info(12) - skipped, most])
		thing.free()
		_say(_apart(await _seen(view, 4), plain) < 0.02, "%s is gone again" % kind)

	var crate := _thing("solid")
	crate.visible = true
	await _settled()
	var skipped := _info(12)
	environment.fog_mode = Environment.FOG_MODE_DEPTH
	environment.fog_enabled = true
	var foggy := await _settled()
	crate.visible = false
	var away := _apart(await _settled(), fog)
	_say(away < 0.02 and _apart(foggy, fog) > 1.0 and _info(12) > skipped, "fog by depth: %.2f from the picture without it, %d left out on the way" % [away, _info(12) - skipped])
	crate.free()
	environment.fog_enabled = false
	environment.fog_mode = Environment.FOG_MODE_EXPONENTIAL
	await _settled()

	# A still lamp's shadow and a reflection probe are drawn once and kept: nothing may be missing from them for good.
	ProjectSettings.set_setting(SHOWN, 31)
	var kept: Array[PackedByteArray] = []
	var moved: Array[PackedByteArray] = []
	for only: bool in [true, false]:
		ProjectSettings.set_setting(ONLY, only)
		await _seen(view, 3)
		var thing := _thing("waves")
		thing.position = Vector3(0.8, 0, 0)
		thing.visible = true
		var lamp := OmniLight3D.new()
		lamp.position = Vector3(-1.5, 2.5, 0.5)
		lamp.light_energy = 4.0
		lamp.shadow_enabled = true
		view.add_child(lamp)
		var probe := ReflectionProbe.new()
		probe.size = Vector3(8, 6, 8)
		view.add_child(probe)
		await _seen(view, 12)
		kept.append(await _settled())
		thing.visible = false
		lamp.visible = false
		probe.visible = false
		# What moves has a pass of its own with motion vectors, and all pipelines are others.
		view.use_taa = true
		var mover := _thing("solid")
		mover.visible = true
		var before := _info(12)
		for k in 200:
			mover.position.x = sin(k * 0.4)
			await RenderingServer.frame_post_draw
			if k > 20 and _info(13) == 0 and _info(11) == 0: break
		if only: _say(_info(12) > before and _info(11) == 0, "it moves: %d left out until all was there" % (_info(12) - before))
		before = _info(12)
		for k in 20:
			mover.position.x = sin(k * 0.4)
			await RenderingServer.frame_post_draw
		_say(_info(12) == before, "it moves on: %d left out" % (_info(12) - before))
		mover.position.x = 0.0
		await _settled()
		moved.append(await _seen(view, 48))
		view.use_taa = false
		mover.free()
		await _settled()
		if only:
			_say(_compiled() == compiled, "%d ubershader pipelines while it's on" % (_compiled() - compiled))
		thing.free()
		lamp.free()
		probe.free()
	_say(_apart(kept[0], kept[1]) < 0.02 and _apart(kept[0], plain) > 1.0, "a lamp's shadow and a probe: %.2f apart with it on and off" % _apart(kept[0], kept[1]))

	_say(_apart(moved[0], moved[1]) < 1.0 and _apart(moved[0], plain) > 3.0, "it stopped, smoothed over time: %.2f apart with it on and off" % _apart(moved[0], moved[1]))

	# Off again: nothing's left out any more.
	await _settled()
	skipped = _info(12)
	var last := _thing("solid")
	last.visible = true
	var end := await _settled()
	_say(_apart(end, with["solid"]) < 0.02 and _info(12) == skipped and _compiled() > compiled, "off again: %.2f from the first picture, %d left out, %d ubershader pipelines" % [_apart(end, with["solid"]), _info(12) - skipped, _compiled() - compiled])
	print("CHECK programs: %s, %d wrong" % ["FAILED" if wrong else "passed", wrong])

# The code for what isn't shown is left out of the color pipelines: the pictures have to stay the same, with and without ubershaders.
func _leave() -> void:
	var environment := _stage()
	var method := RenderingServer.get_current_rendering_method()
	if not ProjectSettings.has_setting(LEAVE) or method != "forward_plus":
		print("CHECK leave: FAILED, there's nothing to check in this engine")
		return
	ProjectSettings.set_setting(SHOWN, 0)
	environment.volumetric_fog_density = 0.08
	# (Not smoothed over time: two pictures of the same have to be the same.)
	environment.volumetric_fog_temporal_reprojection_enabled = false
	for only: bool in [false, true]:
		ProjectSettings.set_setting(ONLY, only)
		for mist: bool in [true, false]:
			environment.volumetric_fog_enabled = mist
			for kind: String in KINDS:
				var thing := _thing(kind)
				thing.visible = true
				ProjectSettings.set_setting(LEAVE, false)
				await _settled()
				var before := await _settled()
				ProjectSettings.set_setting(LEAVE, true)
				var without := await _settled()
				ProjectSettings.set_setting(LEAVE, false)
				var after := await _settled()
				var apart := maxf(_apart(without, before), _apart(without, after))
				var same := _apart(before, after)
				_say(apart <= same + 0.001, "%s%s%s: %.4f from the picture with the code, two of those are %.4f apart" % [kind, " in mist" if mist else "", ", no ubershaders" if only else "", apart, same])
				thing.free()
	environment.volumetric_fog_enabled = false
	# There and back: new pipelines the first time only.
	ProjectSettings.set_setting(ONLY, false)
	var crate := _thing("solid")
	crate.visible = true
	var counts: Array[int] = []
	for leave: bool in [false, true, false, true]:
		ProjectSettings.set_setting(LEAVE, leave)
		var before := _info(10)
		await _settled()
		counts.append(_info(10) - before)
	_say(counts[1] > 0 and counts[2] == 0 and counts[3] == 0, "pipelines made for: first %d, left out %d, not left out again %d, left out again %d" % counts)
	crate.free()
	print("CHECK leave: %s, %d wrong" % ["FAILED" if wrong else "passed", wrong])

func _leave_time() -> void:
	_stage()
	ProjectSettings.set_setting(SHOWN, 0)
	# How long do the pipelines alone take? The shaders are there already, made with the other setting. On the software adapter it's only a hint.
	ProjectSettings.set_setting(ONLY, true)
	var took := {false: 0, true: 0}
	var made := {false: 0, true: 0}
	var idle := 0
	var number := 0
	for round_ in 4:
		for leave: bool in [false, true] if round_ % 2 == 0 else [true, false]:
			ProjectSettings.set_setting(LEAVE, not leave)
			var things: Array[Node3D] = []
			for k in 6:
				var thing := _thing("solid", "ALBEDO = vec3(0.8, 0.2, %f); ROUGHNESS = 0.4;" % (0.001 * (number + 1)))
				number += 1
				thing.visible = true
				things.append(thing)
			await _settled()
			await _settled()
			var from := Time.get_ticks_msec()
			await _settled()
			idle += Time.get_ticks_msec() - from
			var before := _info(10)
			from = Time.get_ticks_msec()
			ProjectSettings.set_setting(LEAVE, leave)
			await _settled()
			took[leave] += Time.get_ticks_msec() - from
			made[leave] += _info(10) - before
			for thing in things:
				thing.free()
	print("CHECK time: %d pipelines took %d ms as they are and %d took %d ms with code left out (waiting for nothing: %d ms)" % [made[false], took[false], made[true], took[true], idle / 2])

# Effects that a project may never use. The sums and distances are for comparing engines: set up at the start or at their first use, they have to look the same.
func _effects() -> void:
	var environment := _stage()
	var crate := _thing("solid")
	crate.visible = true
	print("CHECK effects: drawn with %s, set up at first use: %s" % [RenderingServer.get_current_rendering_method(), ProjectSettings.get_setting(FIRST_USE, "not there")])
	var plain := await _settled()
	print("CHECK effects: nothing %s" % _sum(plain))
	var camera := view.get_camera_3d()
	var blur := CameraAttributesPractical.new()
	blur.dof_blur_far_enabled = true
	blur.dof_blur_far_distance = 2.0
	blur.dof_blur_far_transition = 1.0
	blur.dof_blur_amount = 0.3
	camera.attributes = blur
	await _effect("lens blur", plain)
	var bright := CameraAttributesPractical.new()
	bright.auto_exposure_enabled = true
	bright.auto_exposure_speed = 20.0
	bright.auto_exposure_scale = 0.8
	camera.attributes = bright
	await _effect("auto exposure", plain, 60)
	camera.attributes = null
	view.use_taa = true
	await _effect("taa", plain, 60, 0.02)
	view.use_taa = false
	crate.visible = false
	var skin := MeshInstance3D.new()
	skin.mesh = SphereMesh.new()
	skin.position.y = 0.6
	var soft := StandardMaterial3D.new()
	soft.albedo_color = Color(0.9, 0.6, 0.5)
	skin.material_override = soft
	view.add_child(skin)
	var hard := await _settled()
	soft.subsurf_scatter_enabled = true
	soft.subsurf_scatter_strength = 1.0
	await _effect("subsurface scattering", hard, 10, 0.03)
	skin.free()
	crate.visible = true
	var sparks := GPUParticles3D.new()
	sparks.amount = 64
	sparks.lifetime = 1.0
	sparks.preprocess = 1.0
	sparks.draw_pass_1 = BoxMesh.new()
	(sparks.draw_pass_1 as BoxMesh).size = Vector3(0.2, 0.2, 0.2)
	var flight := ParticleProcessMaterial.new()
	flight.emission_shape = ParticleProcessMaterial.EMISSION_SHAPE_SPHERE
	flight.emission_sphere_radius = 1.0
	flight.gravity = Vector3.ZERO
	sparks.position.y = 1.5
	sparks.use_fixed_seed = true
	sparks.process_material = flight
	view.add_child(sparks)
	await _effect("particles", plain, 60)
	sparks.draw_order = GPUParticles3D.DRAW_ORDER_VIEW_DEPTH
	await _effect("particles, sorted", plain, 60)
	sparks.free()
	crate.free()

	# 2D: a lamp, something in its way, and the distance to that.
	view.disable_3d = true
	view.sdf_scale = Viewport.SDF_SCALE_100_PERCENT
	var white := Image.create_empty(256, 256, false, Image.FORMAT_RGBA8)
	white.fill(Color.WHITE)
	var page := Sprite2D.new()
	page.texture = ImageTexture.create_from_image(white)
	page.position = Vector2(128, 128)
	view.add_child(page)
	var flat := await _seen(view, 10)
	var lamp := PointLight2D.new()
	lamp.texture = page.texture
	lamp.position = Vector2(100, 100)
	lamp.color = Color(0.2, 0.9, 0.3)
	lamp.blend_mode = Light2D.BLEND_MODE_MIX
	view.add_child(lamp)
	await _effect("2D lamp", flat)
	var lit := await _seen(view, 10)
	var post := LightOccluder2D.new()
	post.occluder = OccluderPolygon2D.new()
	post.occluder.polygon = PackedVector2Array([Vector2(130, 130), Vector2(160, 130), Vector2(160, 160), Vector2(130, 160)])
	post.sdf_collision = true
	lamp.shadow_enabled = true
	view.add_child(post)
	await _effect("2D shadow", lit)
	var sun := DirectionalLight2D.new()
	sun.shadow_enabled = true
	sun.rotation = 0.5
	sun.color = Color(0.9, 0.2, 0.2)
	sun.blend_mode = Light2D.BLEND_MODE_MIX
	lamp.visible = false
	view.add_child(sun)
	await _effect("2D sun", flat)
	sun.visible = false
	var far := Shader.new()
	far.code = "shader_type canvas_item;\nvoid fragment() { COLOR = vec4(vec3(clamp(texture_sdf(screen_uv_to_sdf(SCREEN_UV)) / 200.0, 0.0, 1.0)), 1.0); }\n"
	var reader := ShaderMaterial.new()
	reader.shader = far
	page.material = reader
	await _effect("2D distances", flat)
	print("CHECK effects: %s, %d wrong" % ["FAILED" if wrong else "passed", wrong])
	# Last, since the software adapter of the build machines crashes in it.
	view.disable_3d = false
	view.scaling_3d_mode = Viewport.SCALING_3D_MODE_FSR2
	view.scaling_3d_scale = 0.6
	await _effect("fsr2", flat, 60)

func _effect(title: String, without: PackedByteArray, frames := 20, least := 0.3) -> void:
	await _seen(view, 10)
	var picture := await _seen(view, frames)
	var apart := _apart(picture, without)
	if apart < least:
		wrong += 1
	print("CHECK effects: %s%s: %.2f from the picture without it, %s" % ["" if apart >= least else "WRONG, ", title, apart, _sum(picture)])

# Where the thing or its shade is: what does each dot of this picture show?
func _dots(picture: PackedByteArray, shaded: PackedByteArray, unshaded: PackedByteArray, without: PackedByteArray) -> Dictionary:
	var dots := {"both": 0, "shaded": 0, "unshaded": 0, "gone": 0, "other": 0}
	for k in range(0, picture.size(), 3):
		var like: Array[bool] = []
		for other: PackedByteArray in [shaded, unshaded, without]:
			like.append(absi(picture[k] - other[k]) < 3 and absi(picture[k + 1] - other[k + 1]) < 3 and absi(picture[k + 2] - other[k + 2]) < 3)
		if like[0] and like[1]: dots["both"] += 1
		elif like[0]: dots["shaded"] += 1
		elif like[1]: dots["unshaded"] += 1
		elif like[2]: dots["gone"] += 1
		else: dots["other"] += 1
	return dots

func _sum(picture: PackedByteArray) -> String:
	var hash := HashingContext.new()
	hash.start(HashingContext.HASH_SHA256)
	hash.update(picture)
	return hash.finish().hex_encode().left(16)

# Threads load meshes with bones (each makes a uniform set where it's loaded) while a page of small pictures is drawn, some of them
# new each time. Does each still show its own?
func _sets() -> void:
	var view := SubViewport.new()
	view.size = Vector2i(CELLS * CELL, CELLS * CELL)
	view.disable_3d = true
	view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	add_child(view)
	var cells: Array[TextureRect] = []
	var paints: Array[Color] = []
	for k in CELLS * CELLS:
		var cell := TextureRect.new()
		cell.position = Vector2(k % CELLS, k / CELLS) * CELL
		cell.size = Vector2(CELL, CELL)
		cell.stretch_mode = TextureRect.STRETCH_SCALE
		cell.expand_mode = TextureRect.EXPAND_IGNORE_SIZE
		view.add_child(cell)
		cells.append(cell)
		paints.append(Color.BLACK)
		_change(cell, paints, k, k)
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3.ZERO, Vector3.RIGHT, Vector3.UP])
	arrays[Mesh.ARRAY_BONES] = PackedInt32Array([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])
	arrays[Mesh.ARRAY_WEIGHTS] = PackedFloat32Array([1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0])
	var first := ArrayMesh.new()
	first.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	var surfaces: Array = first.get("_surfaces")
	for k in 4:
		await get_tree().process_frame
	var threads: Array[Thread] = []
	for k in 3:
		var t := Thread.new()
		t.start(_load.bind(surfaces, k))
		threads.append(t)
	var from := Time.get_ticks_msec()
	var said := from
	var pictures := 0
	var bad_pictures := 0
	var bad_cells := 0
	var next := 0
	while Time.get_ticks_msec() - from < 50000:
		for k in 48:
			next += 1
			_change(cells[next % cells.size()], paints, next % cells.size(), next)
		await RenderingServer.frame_post_draw
		await RenderingServer.frame_post_draw
		var picture := view.get_texture().get_image()
		pictures += 1
		var bad := 0
		for k in cells.size():
			if not _near(picture.get_pixel(k % CELLS * CELL + CELL / 2, k / CELLS * CELL + CELL / 2), paints[k]):
				bad += 1
		if bad:
			bad_pictures += 1
			bad_cells += bad
			if bad_pictures <= 5:
				print("CHECK sets: picture %d has %d wrong cells" % [pictures, bad])
		if Time.get_ticks_msec() - said > 5000:
			said = Time.get_ticks_msec()
			print("CHECK sets: %d pictures, %d of them wrong (%d cells), %d meshes loaded" % [pictures, bad_pictures, bad_cells, made[0] + made[1] + made[2]])
	stop = true
	for t in threads:
		t.wait_to_finish()
	print("CHECK sets: %s, %d of %d pictures wrong (%d cells), %d meshes loaded" % ["FAILED" if bad_pictures else "passed", bad_pictures, pictures, bad_cells, made[0] + made[1] + made[2]])

func _change(cell: TextureRect, paints: Array[Color], k: int, number: int) -> void:
	var image := Image.create_empty(4, 4, false, Image.FORMAT_RGBA8)
	image.fill(_paint(number))
	paints[k] = _paint(number)
	cell.texture = ImageTexture.create_from_image(image)

func _load(surfaces: Array, k: int) -> void:
	var kept: Array[ArrayMesh] = []
	while not stop:
		for n in 20:
			var mesh := ArrayMesh.new()
			mesh.set("_surfaces", surfaces)      # (as when it's read from a file: made on this thread)
			kept.append(mesh)
			made[k] += 1
		if kept.size() > 200:
			kept = kept.slice(100)
		OS.delay_usec(500)
