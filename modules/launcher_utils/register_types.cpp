#include "register_types.h"

#include "core/class_db.h"
#include "game_archive.h"

void register_launcher_utils_types() {
	ClassDB::register_class<GameArchive>();
}

void unregister_launcher_utils_types() {
}
