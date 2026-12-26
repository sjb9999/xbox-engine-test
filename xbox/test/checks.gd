extends Node
# Two checks of the engine's bookkeeping while threads load things: "check=layers" and "check=sets" in options.txt.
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
	else:
		await _sets()

func _paint(k: int) -> Color:
	# Plain, bright and far from each other; never black.
	return Color8(40 + (k * 67) % 200, 40 + (k * 151) % 200, 40 + (k * 31) % 200)

func _near(a: Color, b: Color) -> bool:
	return absf(a.r - b.r) < 0.03 and absf(a.g - b.g) < 0.03 and absf(a.b - b.b) < 0.03

# A texture of many layers, made while there are several upload workers: does every layer arrive?
func _layers() -> void:
	var wrong := 0
	var seen := 0
	for turn in 8:
		var threads: Array[Thread] = []
		for k in 6:
			var t := Thread.new()
			t.start(_uploads.bind(k + turn))
			threads.append(t)
		for t in threads:
			while t.is_alive():
				await get_tree().process_frame
			t.wait_to_finish()
		for k in 6:
			await get_tree().process_frame
		var images: Array[Image] = []
		for k in 12:
			var image := Image.create_empty(1024, 1024, false, Image.FORMAT_RGBA8)
			image.fill(_paint(k + turn * 12))
			images.append(image)
		var layered := Texture2DArray.new()
		layered.create_from_images(images)
		for k in 4:
			await get_tree().process_frame
		var missing := PackedInt32Array()
		for k in 12:
			var back := layered.get_layer_data(k)
			seen += 1
			for at: Vector2i in [Vector2i(3, 3), Vector2i(512, 512), Vector2i(1020, 1020)]:
				if back == null or not _near(back.get_pixelv(at), _paint(k + turn * 12)):
					missing.append(k)
					wrong += 1
					break
		print("CHECK layers: turn %d, layers that didn't arrive: %s" % [turn, missing])
	print("CHECK layers: %s, %d of %d wrong" % ["FAILED" if wrong else "passed", wrong, seen])

func _uploads(k: int) -> void:
	var kept: Array[ImageTexture] = []
	for n in 12:
		var image := Image.create_empty(1024, 1024, false, Image.FORMAT_RGBA8)
		image.fill(_paint(k * 12 + n))
		kept.append(ImageTexture.create_from_image(image))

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
