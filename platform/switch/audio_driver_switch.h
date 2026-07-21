/**************************************************************************/
/*  audio_driver_switch.h                                                 */
/*  audren-based audio output, ported from the 3.x Switch port.          */
/**************************************************************************/

#pragma once

#include "core/os/mutex.h"
#include "core/os/thread.h"
#include "servers/audio/audio_server.h"
#include "switch_wrapper.h"

class AudioDriverSwitch : public AudioDriver {
	Thread thread;
	Mutex mutex;

	LibnxAudioDriver audren_driver;
	AudioDriverWaveBuf audren_buffers[2];
	size_t audren_pool_size = 0;
	void *audren_pool_ptr = nullptr;
	unsigned int audren_buffer_size = 0;
	unsigned int buffer_size = 0;
	Vector<int32_t> samples_in;
	Vector<int16_t> samples_out;

	Error init_device();

	static void thread_func(void *p_udata);

	unsigned int mix_rate = 48000;
	SpeakerMode speaker_mode = SPEAKER_MODE_STEREO;
	int channels = 2;

	SafeFlag active;
	SafeFlag exit_thread;

public:
	virtual const char *get_name() const override { return "audren"; }

	virtual Error init() override;
	virtual void start() override;
	virtual int get_mix_rate() const override;
	virtual SpeakerMode get_speaker_mode() const override;
	virtual void lock() override;
	virtual void unlock() override;
	virtual void finish() override;

	AudioDriverSwitch() {}
	~AudioDriverSwitch() {}
};
