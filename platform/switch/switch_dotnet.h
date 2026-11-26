/**************************************************************************/
/*  switch_dotnet.h                                                       */
/**************************************************************************/
/* Switch port: C#/.NET via mono-nx. See switch_dotnet.cpp.               */
/**************************************************************************/

#pragma once

#ifdef SWITCH_DOTNET_ENABLED

#include "core/string/ustring.h"

// Where the .NET 9 class library, our GodotSharp.dll and ICU data live.
// No "sdmc:" device prefix: the trusted-assembly list gd_mono builds from it is
// ":"-separated. newlib resolves bare absolute paths on the SD card.
#define SWITCH_DOTNET_DIR "/switch/godot4/dotnet/"

// The name gd_mono asks OS::open_dynamic_library for; it's statically linked.
#define SWITCH_DOTNET_RUNTIME_NAME "monosgen"

// Interpreter mode, native-library shim, ICU. Call before coreclr_initialize.
// False if the class library is missing from the SD card.
bool switch_dotnet_prepare_runtime();

// Framework / override assembly on the SD card for a file name such as
// "System.Runtime.dll" or "GodotSharp.dll"; empty if it isn't one of ours.
String switch_dotnet_find_assembly(const String &p_file_name);

// coreclr_* / mono_* entry points by name (stand-in for dlsym).
void *switch_dotnet_symbol(const String &p_name);

#endif // SWITCH_DOTNET_ENABLED
