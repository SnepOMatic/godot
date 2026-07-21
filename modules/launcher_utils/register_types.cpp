#include "register_types.h"

#include "core/object/class_db.h"
#include "game_archive.h"

void initialize_launcher_utils_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}

	GDREGISTER_CLASS(GameArchive);
}

void uninitialize_launcher_utils_module(ModuleInitializationLevel p_level) {
	if (p_level != MODULE_INITIALIZATION_LEVEL_SCENE) {
		return;
	}
}
