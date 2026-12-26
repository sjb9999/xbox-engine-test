extends Node3D
# The Xbox test: can the console run the engine, its full graphics, 480 Hz physics, and a controller?

const Checks := preload("res://checks.gd")

var label: Label
var camera: Camera3D
var env: Environment
var car: RigidBody3D
var boxes: Array[RigidBody3D] = []
var script_speed := 0.0
var worst := 0.0
var clock := 0.0
var ticks := 0
var ticks_shown := 0
var effects := 0
var angle := 0.0
# The effects go on one at a time, two seconds apart, and each is written down before it is tried: one that freezes the
# graphics chip is the last in the log, and is left out from the next start on.
const STEPS := ["fog", "lamps", "lamp shadows", "ssao", "decal", "reflection probe", "fsr1", "glow", "ssil", "ssr", "taa", "fsr2"]
var step := -1
var step_at := 3.0
var bad: PackedStringArray = []
var lamps: Array[OmniLight3D] = []

func _ready() -> void:
	var check: String = Checks.asked()
	if check != "":
		set_process(false)
		set_physics_process(false)
		set_process_input(false)
		var checks := Checks.new()
		checks.what = check
		add_child(checks)
		return
	script_speed = _script_speed()
	env = Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color(0.05, 0.07, 0.12)
	env.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	env.ambient_light_color = Color(0.5, 0.6, 0.8)
	env.ambient_light_energy = 0.5
	env.tonemap_mode = Environment.TONE_MAPPER_ACES
	var world := WorldEnvironment.new()
	world.environment = env
	add_child(world)
	_read_bad()
	_effects(0)

	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-50, 35, 0)
	sun.light_energy = 1.6
	sun.shadow_enabled = true
	sun.directional_shadow_max_distance = 40.0
	add_child(sun)
	for i in 6:
		var lamp := OmniLight3D.new()
		lamp.light_color = Color.from_hsv(i / 6.0, 0.7, 1.0)
		lamp.light_energy = 3.0
		lamp.omni_range = 6.0
		lamp.position = Vector3(cos(i * TAU / 6) * 7.0, 1.5, sin(i * TAU / 6) * 7.0)
		lamp.visible = false
		lamps.append(lamp)
		add_child(lamp)

	var floor_body := StaticBody3D.new()
	var floor_shape := CollisionShape3D.new()
	var floor_box := BoxShape3D.new()
	floor_box.size = Vector3(40, 1, 40)
	floor_shape.shape = floor_box
	floor_body.add_child(floor_shape)
	var floor_mesh := MeshInstance3D.new()
	var plane := BoxMesh.new()
	plane.size = floor_box.size
	plane.material = _paint(Color(0.55, 0.3, 0.16), 0.9, 0.0)
	floor_mesh.mesh = plane
	floor_body.add_child(floor_mesh)
	floor_body.position.y = -0.5
	add_child(floor_body)

	for i in 80:
		var b := _box(Vector3.ONE * 0.5, _paint(Color.from_hsv(i / 80.0, 0.75, 0.9), 0.35, 0.1), 1.0)
		boxes.append(b)
		_drop(b)
	car = _box(Vector3(0.9, 0.4, 1.5), _paint(Color(0.95, 0.75, 0.1), 0.15, 0.6), 5.0)
	car.position = Vector3(0, 0.6, 5)

	camera = Camera3D.new()
	camera.fov = 55
	add_child(camera)
	camera.make_current()

	label = Label.new()
	label.position = Vector2(70, 50)
	label.add_theme_font_size_override("font_size", 28)
	label.add_theme_constant_override("outline_size", 8)
	label.add_theme_color_override("font_outline_color", Color.BLACK)
	var layer := CanvasLayer.new()
	layer.add_child(label)
	add_child(layer)
	print("TEST ready: script speed %.1f M/s" % script_speed)

func _read_bad() -> void:
	var known := FileAccess.get_file_as_string("user://bad.txt")
	var trying := FileAccess.get_file_as_string("user://trying.txt")
	bad = known.split("\n", false)
	if trying != "" and not bad.has(trying):
		bad.append(trying)
	_write("user://bad.txt", "\n".join(bad))
	_write("user://trying.txt", "")
	print("STEPS left out (froze before): ", bad)

func _write(path: String, text: String) -> void:
	var f := FileAccess.open(path, FileAccess.WRITE)
	f.store_string(text)
	f.close()

func _next_step() -> void:
	step += 1
	if step >= STEPS.size():
		_write("user://trying.txt", "")
		print("STEPS all done; left out: ", bad)
		return
	var what: String = STEPS[step]
	if bad.has(what):
		print("STEPS skipping ", what)
		return
	_write("user://trying.txt", what)
	print("STEPS trying ", what, " at frame ", Engine.get_process_frames())
	var vp := get_viewport()
	match what:
		"fog":
			env.fog_enabled = true
			env.fog_density = 0.01
		"lamps":
			for l in lamps: l.visible = true
		"lamp shadows":
			for l in lamps: l.shadow_enabled = true
		"ssao": env.ssao_enabled = true
		"decal":
			var d := Decal.new()
			d.size = Vector3(10, 2, 10)
			var g := GradientTexture2D.new()
			g.fill = GradientTexture2D.FILL_RADIAL
			d.texture_albedo = g
			d.albedo_mix = 0.5
			add_child(d)
		"reflection probe":
			var p := ReflectionProbe.new()
			p.size = Vector3(40, 12, 40)
			p.position.y = 3.0
			add_child(p)
		"fsr1":
			vp.scaling_3d_mode = Viewport.SCALING_3D_MODE_FSR
			vp.scaling_3d_scale = 0.8
		"glow": env.glow_enabled = true
		"ssil": env.ssil_enabled = true
		"ssr": env.ssr_enabled = true
		"taa": vp.use_taa = true
		"fsr2":
			vp.use_taa = false
			vp.scaling_3d_mode = Viewport.SCALING_3D_MODE_FSR2

func _script_speed() -> float:
	# Plain sums in GDScript: how fast the console runs game code.
	var steps := 1500000
	var from := Time.get_ticks_usec()
	var x := 0.1
	var v := Vector3(0.1, 0.2, 0.3)
	for i in steps:
		x = x * 0.999 + sqrt(absf(x)) * 0.001
		v = v * 0.999 + Vector3.UP * x
	var took := Time.get_ticks_usec() - from
	return steps / float(maxi(took, 1)) + v.x * 0.0

func _paint(c: Color, rough: float, metal: float) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = c
	m.roughness = rough
	m.metallic = metal
	return m

func _box(size: Vector3, mat: Material, mass: float) -> RigidBody3D:
	var b := RigidBody3D.new()
	b.mass = mass
	var s := CollisionShape3D.new()
	var shape := BoxShape3D.new()
	shape.size = size
	s.shape = shape
	b.add_child(s)
	var m := MeshInstance3D.new()
	var mesh := BoxMesh.new()
	mesh.size = size
	mesh.material = mat
	m.mesh = mesh
	b.add_child(m)
	add_child(b)
	return b

func _drop(b: RigidBody3D) -> void:
	b.position = Vector3(randf_range(-4, 4), randf_range(4, 14), randf_range(-4, 4))
	b.rotation = Vector3(randf() * TAU, randf() * TAU, 0)
	b.linear_velocity = Vector3.ZERO
	b.angular_velocity = Vector3.ZERO
	b.reset_physics_interpolation()

func _effects(level: int) -> void:
	effects = level
	env.glow_enabled = level >= 1
	env.ssao_enabled = level >= 1
	env.ssr_enabled = level >= 2
	env.ssil_enabled = level >= 2
	env.sdfgi_enabled = false   # (left out of the Xbox build)

func _physics_process(_delta: float) -> void:
	ticks += 1
	var steer := Input.get_joy_axis(0, JOY_AXIS_LEFT_X)
	var gas := Input.get_joy_axis(0, JOY_AXIS_TRIGGER_RIGHT) - Input.get_joy_axis(0, JOY_AXIS_TRIGGER_LEFT)
	if absf(gas) > 0.03:
		car.apply_central_force(-car.global_basis.z * gas * 90.0)
	if absf(steer) > 0.05:
		car.apply_torque(Vector3.UP * -steer * 25.0)
	if car.position.y < -5.0:
		car.position = Vector3(0, 0.6, 5)
		car.linear_velocity = Vector3.ZERO

func _input(event: InputEvent) -> void:
	if event is InputEventJoypadButton and event.pressed:
		match event.button_index:
			JOY_BUTTON_A:
				Input.start_joy_vibration(event.device, 0.4, 0.8, 0.4)
				for b in boxes:
					_drop(b)
			JOY_BUTTON_X:
				_effects((effects + 1) % 3)

func _process(delta: float) -> void:
	angle += delta * 0.15 + Input.get_joy_axis(0, JOY_AXIS_RIGHT_X) * delta * 2.0
	camera.position = Vector3(sin(angle) * 14.0, 6.5, cos(angle) * 14.0)
	camera.look_at(Vector3(0, 0.8, 0))
	worst = maxf(worst, delta)
	if step < STEPS.size() and Time.get_ticks_msec() / 1000.0 > step_at and Engine.get_process_frames() > 60:
		step_at = Time.get_ticks_msec() / 1000.0 + 2.0
		_next_step()
	clock += delta
	if clock < 0.5:
		return
	var pads := Input.get_connected_joypads()
	var size := get_viewport().get_visible_rect().size
	label.text = "\n".join([
		"XBOX ENGINE TEST",
		"",
		"Frames a second   %d   (slowest frame %.1f ms)" % [Engine.get_frames_per_second(), worst * 1000.0],
		"Physics            %d a second, %.2f ms each" % [roundi((ticks - ticks_shown) / clock), Performance.get_monitor(Performance.TIME_PHYSICS_PROCESS) * 1000.0],
		"Graphics           %s, %s" % [RenderingServer.get_current_rendering_method(), RenderingServer.get_video_adapter_name()],
		"Picture            %d x %d, effects: %s" % [DisplayServer.window_get_size().x, DisplayServer.window_get_size().y, "all tried" if step >= STEPS.size() else ("none yet" if step < 0 else STEPS[step])],
		"Game code speed   %.1f million steps a second" % script_speed,
		"Video memory      %d MB" % (RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_VIDEO_MEM_USED) / 1048576),
		"Controller         %s" % ("not found" if pads.is_empty() else "%s  stick %.2f  trigger %.2f" % [Input.get_joy_name(pads[0]), Input.get_joy_axis(pads[0], JOY_AXIS_LEFT_X), Input.get_joy_axis(pads[0], JOY_AXIS_TRIGGER_RIGHT)]),
		"",
		"RT / LT  push the yellow block     Left stick  turn it",
		"A  drop the boxes and rumble        X  change the effects",
	])
	if Engine.get_process_frames() < 1500:
		print("TEST ", label.text.replace("\n", " | "), " view ", size)
	worst = 0.0
	ticks_shown = ticks
	clock = 0.0
