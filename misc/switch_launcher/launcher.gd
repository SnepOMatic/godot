# Godot Loader — Switch game launcher.
#
# Scans sdmc:/godot/ for .pck / .zip / .apk archives containing Godot 3.x
# games (via the GameArchive engine class), shows them in an icon grid in
# the same style as the Ren'Py Switch loader, and boots the selection by
# relaunching this NRO with --main-pack (OS.execute on Switch does
# envSetNextLoad, so the engine restarts cleanly into the game).

extends Control

const ENGINE_VERSION := "3.6.0"

const COLS := 4
const ICON := 256
const CELL_W := 320 # 1280 / COLS
const TITLE_H := 40
const HEADER_H := 52
const FOOTER_H := 40

const COL_BG := Color(0.11, 0.12, 0.15)
const COL_BANNER := Color(0.16, 0.17, 0.22)
const COL_TILE := Color(0.20, 0.22, 0.28)
const COL_TILE_FOCUS := Color(0.28, 0.42, 0.72)
const COL_TEXT := Color(0.92, 0.93, 0.95)
const COL_DIM := Color(0.60, 0.62, 0.68)

var games := []
var _grid: GridContainer
var _scroll: ScrollContainer
var _status: Label
var _footer: Label


func _games_dir() -> String:
	return "sdmc:/godot/" if OS.get_name() == "Switch" else "godot_games/"


func _ready() -> void:
	_ensure_pad_bindings()
	_build_chrome()
	call_deferred("_scan")


func _ensure_pad_bindings() -> void:
	# Default 3.x input map lacks gamepad events on some ui_* actions;
	# make sure A activates and B exits on the first controller.
	var pairs := { "ui_accept": JOY_BUTTON_0, "ui_cancel": JOY_BUTTON_1 }
	for action in pairs:
		var have := false
		for ev in InputMap.get_action_list(action):
			if ev is InputEventJoypadButton:
				have = true
		if not have:
			var ev := InputEventJoypadButton.new()
			ev.device = -1
			ev.button_index = pairs[action]
			InputMap.action_add_event(action, ev)


func _build_chrome() -> void:
	# Header banner.
	var header := ColorRect.new()
	header.color = COL_BANNER
	header.rect_min_size = Vector2(0, HEADER_H)
	header.anchor_right = 1.0
	header.margin_bottom = HEADER_H
	add_child(header)

	var title := Label.new()
	title.text = "Godot Loader"
	title.anchor_right = 1.0
	title.margin_bottom = HEADER_H
	title.align = Label.ALIGN_CENTER
	title.valign = Label.VALIGN_CENTER
	title.add_color_override("font_color", COL_TEXT)
	add_child(title)

	# Footer strip.
	var footer_bg := ColorRect.new()
	footer_bg.color = COL_BANNER
	footer_bg.anchor_top = 1.0
	footer_bg.anchor_right = 1.0
	footer_bg.anchor_bottom = 1.0
	footer_bg.margin_top = -FOOTER_H
	add_child(footer_bg)

	_footer = Label.new()
	_footer.anchor_top = 1.0
	_footer.anchor_right = 1.0
	_footer.anchor_bottom = 1.0
	_footer.margin_top = -FOOTER_H
	_footer.align = Label.ALIGN_CENTER
	_footer.valign = Label.VALIGN_CENTER
	_footer.add_color_override("font_color", COL_DIM)
	_footer.text = "Godot " + ENGINE_VERSION
	add_child(_footer)

	# Centered status label (loading progress / empty & error states).
	_status = Label.new()
	_status.anchor_right = 1.0
	_status.anchor_bottom = 1.0
	_status.align = Label.ALIGN_CENTER
	_status.valign = Label.VALIGN_CENTER
	_status.add_color_override("font_color", COL_TEXT)
	add_child(_status)

	# Scrollable game grid between header and footer.
	_scroll = ScrollContainer.new()
	_scroll.anchor_right = 1.0
	_scroll.anchor_bottom = 1.0
	_scroll.margin_top = HEADER_H + 20
	_scroll.margin_bottom = -FOOTER_H
	_scroll.follow_focus = true
	add_child(_scroll)

	var center := CenterContainer.new()
	center.size_flags_horizontal = SIZE_EXPAND_FILL
	_scroll.add_child(center)

	_grid = GridContainer.new()
	_grid.columns = COLS
	_grid.add_constant_override("hseparation", CELL_W - ICON)
	_grid.add_constant_override("vseparation", 28)
	center.add_child(_grid)


func _scan() -> void:
	if not ClassDB.class_exists("GameArchive"):
		_status.text = "GameArchive class missing.\nThis build was compiled without modules/launcher_utils."
		return

	var dir := _games_dir()
	var ga = ClassDB.instance("GameArchive")

	# Enumerate candidates first so the loading screen can show "x of y",
	# then inspect one per frame so progress actually renders.
	var candidates := []
	var d := Directory.new()
	if d.open(dir) == OK:
		d.list_dir_begin(true, true)
		var fn := d.get_next()
		while fn != "":
			if not d.current_is_dir() and fn.get_extension().to_lower() in ["pck", "zip", "apk"]:
				candidates.append(fn)
			fn = d.get_next()
		d.list_dir_end()
	candidates.sort()

	for i in candidates.size():
		_status.text = "Loading game %d of %d..." % [i + 1, candidates.size()]
		yield(get_tree(), "idle_frame")
		var info: Dictionary = ga.inspect(dir.plus_file(candidates[i]))
		if info["valid"]:
			if info["title"] == "":
				info["title"] = candidates[i].get_basename()
			games.append(info)

	_status.text = ""
	_footer.text = "Godot %s   •   %d game%s   •   %s" % [ENGINE_VERSION, games.size(), "" if games.size() == 1 else "s", dir]

	if games.empty():
		_status.text = "No games found.\n\nPut .pck, .zip or .apk files in %s" % dir
		return

	for info in games:
		_grid.add_child(_make_tile(info))
	_grid.get_child(0).grab_focus()


func _make_tile(info: Dictionary) -> Control:
	var tile := Button.new()
	tile.rect_min_size = Vector2(ICON, ICON + TITLE_H)
	tile.flat = true
	tile.connect("pressed", self, "_launch", [info["path"]])
	tile.connect("focus_entered", self, "_on_tile_focus", [tile, true])
	tile.connect("focus_exited", self, "_on_tile_focus", [tile, false])

	var bg := ColorRect.new()
	bg.name = "bg"
	bg.color = COL_TILE
	bg.rect_size = Vector2(ICON, ICON)
	bg.mouse_filter = Control.MOUSE_FILTER_IGNORE
	tile.add_child(bg)

	if info["icon"] != null:
		var tex := ImageTexture.new()
		tex.create_from_image(info["icon"])
		var tr := TextureRect.new()
		tr.texture = tex
		tr.expand = true
		tr.stretch_mode = TextureRect.STRETCH_KEEP_ASPECT_CENTERED
		tr.rect_size = Vector2(ICON - 8, ICON - 8)
		tr.rect_position = Vector2(4, 4)
		tr.mouse_filter = Control.MOUSE_FILTER_IGNORE
		tile.add_child(tr)
	else:
		# Placeholder: first letter of the title, big and centered.
		var ph := Label.new()
		ph.text = String(info["title"]).substr(0, 1).to_upper()
		ph.rect_size = Vector2(ICON, ICON)
		ph.align = Label.ALIGN_CENTER
		ph.valign = Label.VALIGN_CENTER
		ph.add_color_override("font_color", COL_DIM)
		ph.mouse_filter = Control.MOUSE_FILTER_IGNORE
		tile.add_child(ph)

	var title := Label.new()
	title.text = info["title"]
	title.rect_position = Vector2(0, ICON + 6)
	title.rect_size = Vector2(ICON, TITLE_H - 6)
	title.align = Label.ALIGN_CENTER
	title.clip_text = true
	title.add_color_override("font_color", COL_TEXT)
	title.mouse_filter = Control.MOUSE_FILTER_IGNORE
	tile.add_child(title)

	# Small format badge in the tile corner (pck / zip / apk).
	var badge := Label.new()
	badge.text = info["kind"]
	badge.rect_position = Vector2(8, 8)
	badge.add_color_override("font_color", COL_DIM)
	badge.mouse_filter = Control.MOUSE_FILTER_IGNORE
	tile.add_child(badge)

	return tile


func _on_tile_focus(tile: Button, focused: bool) -> void:
	tile.get_node("bg").color = COL_TILE_FOCUS if focused else COL_TILE


func _launch(path: String) -> void:
	_status.text = "Launching..."
	# On Switch OS.execute() sets the next NRO to load (envSetNextLoad);
	# quitting then hands control to the engine relaunch with the game
	# mounted as the main pack. On desktop this spawns a second process,
	# which is handy for testing the launcher itself.
	OS.execute(OS.get_executable_path(), ["--main-pack", path], false)
	yield(get_tree(), "idle_frame")
	get_tree().quit()


func _input(event: InputEvent) -> void:
	if event.is_action_pressed("ui_cancel"):
		get_tree().quit() # back to hbmenu
