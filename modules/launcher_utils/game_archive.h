/**************************************************************************/
/*  game_archive.h                                                        */
/*  Introspection of Godot game archives (.pck / .zip / .apk) without    */
/*  mounting them into res://. Used by the Switch game launcher.         */
/**************************************************************************/

#ifndef GAME_ARCHIVE_H
#define GAME_ARCHIVE_H

#include "core/image.h"
#include "core/reference.h"

class GameArchive : public Reference {
	GDCLASS(GameArchive, Reference);

protected:
	static void _bind_methods();

public:
	// Returns an Array of Dictionaries for every recognizable Godot game
	// archive directly inside p_dir. Keys: path (String), kind ("pck",
	// "zip" or "apk"), title (String, may be ""), icon (Image or null),
	// valid (bool).
	Array scan(const String &p_dir);

	// Inspect a single archive; same Dictionary as above.
	Dictionary inspect(const String &p_path);

	GameArchive() {}
};

#endif // GAME_ARCHIVE_H
