extends Node
# Two checks of the engine's bookkeeping while threads load things: "check=layers" and "check=sets" in options.txt,
# and one of the elements that go through the light clusters: "check=lamps".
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
	var wrong := 0
	for thing in things:
		thing[1].visible = true
		for shown: int in [0, thing[2], 31 - thing[2], 31]:
			ProjectSettings.set_setting(SHOWN, shown)
			var apart := _apart(await _seen(view, 12), plain)
			var wanted: bool = shown & thing[2] != 0
			if (apart > 1.5) != wanted or (not wanted and apart > 0.1):
				wrong += 1
			print("CHECK lamps: %s, setting %d: %.2f from the picture without it" % [thing[0], shown, apart])
		thing[1].visible = false
	print("CHECK lamps: %s, %d of 16 wrong" % ["FAILED" if wrong else "passed", wrong])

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
