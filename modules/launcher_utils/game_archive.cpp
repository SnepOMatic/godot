/**************************************************************************/
/*  game_archive.cpp                                                      */
/**************************************************************************/

#include "game_archive.h"

#include "core/io/marshalls.h"
#include "core/io/zip_io.h"
#include "core/os/dir_access.h"
#include "core/os/file_access.h"

// 256 MB cap on any single entry we inflate (icons / project.binary).
#define GA_MAX_ENTRY_SIZE (256 * 1024 * 1024)

struct GAPckEntry {
	uint64_t ofs = 0;
	uint64_t size = 0;
};

static bool _pck_read_index(FileAccess *f, Map<String, GAPckEntry> &r_files) {
	if (f->get_32() != 0x43504447) { // "GDPC"
		return false;
	}
	uint32_t version = f->get_32();
	if (version != 1) { // Godot 3.x pack format
		return false;
	}
	f->get_32(); // ver_major
	f->get_32(); // ver_minor
	f->get_32(); // ver_patch
	for (int i = 0; i < 16; i++) {
		f->get_32(); // reserved
	}
	uint32_t count = f->get_32();
	for (uint32_t i = 0; i < count; i++) {
		uint32_t sl = f->get_32();
		if (sl == 0 || sl > 8192 || f->eof_reached()) {
			return false;
		}
		CharString cs;
		cs.resize(sl + 1);
		f->get_buffer((uint8_t *)cs.ptr(), sl);
		cs[sl] = 0;
		String path;
		path.parse_utf8(cs.ptr());

		GAPckEntry e;
		e.ofs = f->get_64();
		e.size = f->get_64();
		uint8_t md5[16];
		f->get_buffer(md5, 16);
		r_files[path] = e;
	}
	return true;
}

static bool _pck_entry_bytes(FileAccess *f, const GAPckEntry &p_entry, PoolVector<uint8_t> &r_data) {
	if (p_entry.size > GA_MAX_ENTRY_SIZE) {
		return false;
	}
	f->seek(p_entry.ofs);
	r_data.resize(p_entry.size);
	PoolVector<uint8_t>::Write w = r_data.write();
	return f->get_buffer(w.ptr(), p_entry.size) == (uint64_t)p_entry.size;
}

static bool _zip_entry_bytes(unzFile p_zip, const String &p_name, PoolVector<uint8_t> &r_data) {
	if (unzLocateFile(p_zip, p_name.utf8().get_data(), 1) != UNZ_OK) {
		return false;
	}
	unz_file_info64 info;
	if (unzGetCurrentFileInfo64(p_zip, &info, nullptr, 0, nullptr, 0, nullptr, 0) != UNZ_OK) {
		return false;
	}
	if (info.uncompressed_size > GA_MAX_ENTRY_SIZE) {
		return false;
	}
	if (unzOpenCurrentFile(p_zip) != UNZ_OK) {
		return false;
	}
	r_data.resize(info.uncompressed_size);
	PoolVector<uint8_t>::Write w = r_data.write();
	int read = unzReadCurrentFile(p_zip, w.ptr(), info.uncompressed_size);
	unzCloseCurrentFile(p_zip);
	return read == (int)info.uncompressed_size;
}

static bool _zip_has(unzFile p_zip, const char *p_name) {
	return unzLocateFile(p_zip, p_name, 1) == UNZ_OK;
}

// Parse a project.binary (ECFG) buffer, extracting only the settings the
// launcher cares about into r_settings.
static bool _parse_ecfg(const PoolVector<uint8_t> &p_data, Dictionary &r_settings) {
	PoolVector<uint8_t>::Read r = p_data.read();
	const uint8_t *buf = r.ptr();
	uint64_t len = p_data.size();
	if (len < 8 || buf[0] != 'E' || buf[1] != 'C' || buf[2] != 'F' || buf[3] != 'G') {
		return false;
	}
	uint64_t pos = 4;
	uint32_t count = decode_uint32(&buf[pos]);
	pos += 4;
	for (uint32_t i = 0; i < count; i++) {
		if (pos + 4 > len) {
			return false;
		}
		uint32_t slen = decode_uint32(&buf[pos]);
		pos += 4;
		if (slen > 8192 || pos + slen + 4 > len) {
			return false;
		}
		String key;
		key.parse_utf8((const char *)&buf[pos], slen);
		pos += slen;
		uint32_t vlen = decode_uint32(&buf[pos]);
		pos += 4;
		if (pos + vlen > len) {
			return false;
		}
		if (key == "application/config/name" || key == "application/config/icon") {
			Variant value;
			if (decode_variant(value, &buf[pos], vlen, nullptr, false) == OK) {
				r_settings[key] = value;
			}
		}
		pos += vlen;
	}
	return true;
}

// Crude extraction of config/name from a text project.godot buffer, for
// unexported (development) zips.
static void _parse_project_text(const PoolVector<uint8_t> &p_data, Dictionary &r_settings) {
	PoolVector<uint8_t>::Read r = p_data.read();
	String text;
	text.parse_utf8((const char *)r.ptr(), p_data.size());

	Vector<String> lines = text.split("\n");
	for (int i = 0; i < lines.size(); i++) {
		String l = lines[i].strip_edges();
		if (l.begins_with("config/name=")) {
			String v = l.get_slice("=", 1).strip_edges();
			if (v.length() >= 2 && v[0] == '"') {
				r_settings["application/config/name"] = v.substr(1, v.length() - 2);
			}
		} else if (l.begins_with("config/icon=")) {
			String v = l.get_slice("=", 1).strip_edges();
			if (v.length() >= 2 && v[0] == '"') {
				r_settings["application/config/icon"] = v.substr(1, v.length() - 2);
			}
		}
	}
}

// Extract the base image from a StreamTexture (.stex) buffer. Only the
// lossless (embedded PNG/WebP) encodings are supported, which is what the
// importer produces for 2D icons.
static Ref<Image> _stex_to_image(const PoolVector<uint8_t> &p_data) {
	PoolVector<uint8_t>::Read r = p_data.read();
	const uint8_t *buf = r.ptr();
	uint64_t len = p_data.size();
	if (len < 28 || buf[0] != 'G' || buf[1] != 'D' || buf[2] != 'S' || buf[3] != 'T') {
		return Ref<Image>();
	}
	uint32_t df = decode_uint32(&buf[16]);
	const uint32_t FORMAT_BIT_PNG = 1 << 20;
	const uint32_t FORMAT_BIT_WEBP = 1 << 21;
	if (!(df & (FORMAT_BIT_PNG | FORMAT_BIT_WEBP))) {
		return Ref<Image>(); // VRAM-compressed; not worth decoding for a tile
	}
	uint32_t size = decode_uint32(&buf[24]); // first mip = full image
	if (28 + (uint64_t)size > len) {
		return Ref<Image>();
	}
	PoolVector<uint8_t> img_data;
	img_data.resize(size);
	{
		PoolVector<uint8_t>::Write w = img_data.write();
		memcpy(w.ptr(), &buf[28], size);
	}
	Ref<Image> img;
	img.instance();
	Error err = (df & FORMAT_BIT_PNG) ? img->load_png_from_buffer(img_data) : img->load_webp_from_buffer(img_data);
	if (err != OK) {
		return Ref<Image>();
	}
	return img;
}

// Pull the remapped resource path (path="res://.import/...") out of a text
// .import file.
static String _import_remap_path(const PoolVector<uint8_t> &p_data) {
	PoolVector<uint8_t>::Read r = p_data.read();
	String text;
	text.parse_utf8((const char *)r.ptr(), p_data.size());
	Vector<String> lines = text.split("\n");
	for (int i = 0; i < lines.size(); i++) {
		String l = lines[i].strip_edges();
		if (l.begins_with("path=") || l.begins_with("path.s3tc=")) {
			String v = l.get_slice("=", 1).strip_edges();
			if (v.length() >= 2 && v[0] == '"') {
				return v.substr(1, v.length() - 2);
			}
		}
	}
	return "";
}

static Ref<Image> _image_from_buffer(const String &p_name, const PoolVector<uint8_t> &p_data) {
	Ref<Image> img;
	img.instance();
	String ext = p_name.get_extension().to_lower();
	Error err = ERR_FILE_UNRECOGNIZED;
	if (ext == "png") {
		err = img->load_png_from_buffer(p_data);
	} else if (ext == "jpg" || ext == "jpeg") {
		err = img->load_jpg_from_buffer(p_data);
	} else if (ext == "webp") {
		err = img->load_webp_from_buffer(p_data);
	}
	if (err != OK) {
		return Ref<Image>();
	}
	return img;
}

Dictionary GameArchive::inspect(const String &p_path) {
	Dictionary out;
	out["path"] = p_path;
	out["title"] = "";
	out["icon"] = Variant();
	out["valid"] = false;

	String ext = p_path.get_extension().to_lower();
	Dictionary settings;
	String icon_rel; // path of the icon inside the archive

	if (ext == "pck") {
		out["kind"] = "pck";
		FileAccessRef f = FileAccess::open(p_path, FileAccess::READ);
		if (!f) {
			return out;
		}
		Map<String, GAPckEntry> files;
		if (!_pck_read_index(f.f, files)) {
			return out;
		}

		PoolVector<uint8_t> data;
		if (files.has("res://project.binary") && _pck_entry_bytes(f.f, files["res://project.binary"], data)) {
			if (!_parse_ecfg(data, settings)) {
				return out;
			}
		} else if (files.has("res://project.godot") && _pck_entry_bytes(f.f, files["res://project.godot"], data)) {
			_parse_project_text(data, settings);
		} else {
			return out;
		}
		out["valid"] = true;

		String icon_res = settings.has("application/config/icon") ? (String)settings["application/config/icon"] : "res://icon.png";
		Ref<Image> img;
		PoolVector<uint8_t> icon_data;
		if (files.has(icon_res) && _pck_entry_bytes(f.f, files[icon_res], icon_data)) {
			img = _image_from_buffer(icon_res, icon_data);
		} else if (files.has(icon_res + ".import")) {
			// Exported projects strip the raw image and keep the imported
			// .stex plus a .import remap pointing at it.
			PoolVector<uint8_t> remap_data;
			if (_pck_entry_bytes(f.f, files[icon_res + ".import"], remap_data)) {
				String stex = _import_remap_path(remap_data);
				PoolVector<uint8_t> stex_data;
				if (stex != "" && files.has(stex) && _pck_entry_bytes(f.f, files[stex], stex_data)) {
					img = _stex_to_image(stex_data);
				}
			}
		}
		if (img.is_valid()) {
			out["icon"] = img;
		}
	} else if (ext == "zip" || ext == "apk") {
		out["kind"] = ext;
		FileAccess *f = nullptr;
		zlib_filefunc_def io = zipio_create_io_from_file(&f);
		unzFile zip = unzOpen2(p_path.utf8().get_data(), &io);
		if (!zip) {
			return out;
		}

		// Godot Android exports keep the project under assets/.
		String root;
		if (!_zip_has(zip, "project.binary") && !_zip_has(zip, "project.godot")) {
			if (_zip_has(zip, "assets/project.binary") || _zip_has(zip, "assets/project.godot")) {
				root = "assets/";
			} else {
				unzClose(zip);
				return out;
			}
		}

		PoolVector<uint8_t> data;
		if (_zip_entry_bytes(zip, root + "project.binary", data)) {
			if (!_parse_ecfg(data, settings)) {
				unzClose(zip);
				return out;
			}
		} else if (_zip_entry_bytes(zip, root + "project.godot", data)) {
			_parse_project_text(data, settings);
		} else {
			unzClose(zip);
			return out;
		}
		out["valid"] = true;

		String icon_res = settings.has("application/config/icon") ? (String)settings["application/config/icon"] : "res://icon.png";
		String icon_in_zip = root + icon_res.trim_prefix("res://");
		Ref<Image> img;
		PoolVector<uint8_t> icon_data;
		if (_zip_entry_bytes(zip, icon_in_zip, icon_data)) {
			img = _image_from_buffer(icon_in_zip, icon_data);
		} else if (_zip_entry_bytes(zip, icon_in_zip + ".import", icon_data)) {
			String stex = _import_remap_path(icon_data);
			PoolVector<uint8_t> stex_data;
			if (stex != "" && _zip_entry_bytes(zip, root + stex.trim_prefix("res://"), stex_data)) {
				img = _stex_to_image(stex_data);
			}
		}
		if (img.is_valid()) {
			out["icon"] = img;
		}
		unzClose(zip);
	} else {
		out["kind"] = "unknown";
		return out;
	}

	if (settings.has("application/config/name")) {
		out["title"] = settings["application/config/name"];
	}
	return out;
}

Array GameArchive::scan(const String &p_dir) {
	Array result;

	DirAccess *da = DirAccess::open(p_dir);
	if (!da) {
		return result;
	}

	Vector<String> candidates;
	da->list_dir_begin();
	String fn = da->get_next();
	while (fn != "") {
		if (!da->current_is_dir() && !fn.begins_with(".")) {
			String ext = fn.get_extension().to_lower();
			if (ext == "pck" || ext == "zip" || ext == "apk") {
				candidates.push_back(fn);
			}
		}
		fn = da->get_next();
	}
	da->list_dir_end();
	memdelete(da);

	candidates.sort();
	for (int i = 0; i < candidates.size(); i++) {
		Dictionary d = inspect(p_dir.plus_file(candidates[i]));
		if (d["valid"]) {
			result.push_back(d);
		}
	}
	return result;
}

void GameArchive::_bind_methods() {
	ClassDB::bind_method(D_METHOD("scan", "dir"), &GameArchive::scan);
	ClassDB::bind_method(D_METHOD("inspect", "path"), &GameArchive::inspect);
}
