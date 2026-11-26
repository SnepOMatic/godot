/**************************************************************************/
/*  os_switch.h                                                           */
/**************************************************************************/

#pragma once

#include "drivers/unix/os_unix.h"

#include "audio_driver_switch.h"

class OS_Switch : public OS_Unix {
	MainLoop *main_loop = nullptr;
	String executable_path;
	String reported_os_name = "Switch";
	String dksh_cache_path;
	AudioDriverSwitch driver_switch;

protected:
	virtual void initialize() override;
	virtual void initialize_joypads() override;
	virtual void set_main_loop(MainLoop *p_main_loop) override;
	virtual void delete_main_loop() override;
	virtual void finalize() override;

public:
	virtual String get_name() const override;
	void set_reported_os_name(const String &p_name);

	// Path to the baked DKSH shader cache (from --switch-dksh=), or empty if the
	// game has none (GL path). Consumed by the deko3d shader loader.
	void set_dksh_cache_path(const String &p_path) { dksh_cache_path = p_path; }
	String get_dksh_cache_path() const { return dksh_cache_path; }

	bool perf_logging = false;
	// --switch-render-scale=<0.25..1>: the root viewport's 3D render scale, held
	// there every frame (games may set their own from a settings menu). 0 = off.
	float forced_render_scale = 0.0f;
	// --switch-setting=rendering/anti_aliasing/quality/{msaa_3d,screen_space_aa}=N:
	// also held on the root viewport every frame. -1 = not forced.
	int forced_msaa_3d = -1;
	int forced_screen_space_aa = -1;
	virtual String get_distribution_name() const override;
	virtual String get_version() const override;

	virtual int get_processor_count() const override;

	virtual MainLoop *get_main_loop() const override;

	virtual bool _check_internal_feature_support(const String &p_feature) override;

	virtual Error get_entropy(uint8_t *r_buffer, int p_bytes) override;

	// No dynamic linking on Horizon homebrew: GDExtension is unavailable
	// (static linking may come later, following the iOS model).
	virtual Error open_dynamic_library(const String &p_path, void *&p_library_handle, GDExtensionData *p_data = nullptr) override;
	virtual Error close_dynamic_library(void *p_library_handle) override;
	virtual Error get_dynamic_library_symbol_handle(void *p_library_handle, const String &p_name, void *&p_symbol_handle, bool p_optional = false) override;

	// No fork/exec on Horizon. create_process() sets the next NRO to load
	// (takes effect when the engine quits), which is how the loader and the
	// .pck file association boot games.
	virtual Error execute(const String &p_path, const List<String> &p_arguments, String *r_pipe = nullptr, int *r_exitcode = nullptr, bool read_stderr = false, Mutex *p_pipe_mutex = nullptr, bool p_open_console = false) override;
	virtual Dictionary execute_with_pipe(const String &p_path, const List<String> &p_arguments, bool p_blocking = true) override;
	virtual Error create_process(const String &p_path, const List<String> &p_arguments, ProcessID *r_child_id = nullptr, bool p_open_console = false) override;
	virtual Error kill(const ProcessID &p_pid) override;
	virtual bool is_process_running(const ProcessID &p_pid) const override;
	virtual int get_process_exit_code(const ProcessID &p_pid) const override;

	// Horizon has no system fonts Godot can use, so text a game's own fonts can't
	// draw (symbols, runes, braille... that PC builds borrow from the OS) shows
	// as boxes. These offer fonts bundled in the NRO (romfs:/fonts/) plus any
	// the user drops into sdmc:/godot/fonts/ as the "system" fallback fonts.
	virtual Vector<String> get_system_fonts() const override;
	virtual String get_system_font_path(const String &p_font_name, int p_weight = 400, int p_stretch = 100, bool p_italic = false) const override;
	virtual Vector<String> get_system_font_path_for_text(const String &p_font_name, const String &p_text, const String &p_locale = String(), const String &p_script = String(), int p_weight = 400, int p_stretch = 100, bool p_italic = false) const override;

	virtual String get_executable_path() const override;
	void set_executable_path(const char *p_path);

	virtual String get_data_path() const override;
	virtual String get_config_path() const override;
	virtual String get_cache_path() const override;
	virtual String get_user_data_dir(const String &p_user_dir) const override;

	void run();

	OS_Switch();
};
