/**************************************************************************/
/*  audio_driver_switch.cpp                                               */
/**************************************************************************/

#include "audio_driver_switch.h"

#include "core/config/project_settings.h"
#include "core/os/os.h"

#include <malloc.h>
#include <string.h>

static const AudioRendererConfig audren_config = {
	.output_rate = AudioRendererOutputRate_48kHz,
	.num_voices = 24,
	.num_effects = 0,
	.num_sinks = 1,
	.num_mix_objs = 1,
	.num_mix_buffers = 2,
};

Error AudioDriverSwitch::init_device() {
	int latency = GLOBAL_GET("audio/driver/output_latency");
	// audren's output stage runs at 48 kHz; mix there directly.
	mix_rate = 48000;
	channels = 2;
	speaker_mode = SPEAKER_MODE_STEREO;
	buffer_size = Math::closest_power_of_2(latency * mix_rate / 1000);
	samples_in.resize(buffer_size * channels);
	samples_out.resize(buffer_size * channels);

	Result res = audrenInitialize(&audren_config);
	ERR_FAIL_COND_V_MSG(R_FAILED(res), ERR_CANT_OPEN, "audrenInitialize failed.");
	res = audrvCreate(&audren_driver, &audren_config, 2);
	ERR_FAIL_COND_V_MSG(R_FAILED(res), ERR_CANT_OPEN, "audrvCreate failed.");

	audren_buffer_size = sizeof(int16_t) * buffer_size * channels;
	audren_pool_size = ((audren_buffer_size * 2) + 0xFFF) & ~0xFFF;
	audren_pool_ptr = memalign(0x1000, audren_pool_size);
	ERR_FAIL_NULL_V(audren_pool_ptr, ERR_OUT_OF_MEMORY);
	memset(audren_pool_ptr, 0, audren_pool_size);

	for (int i = 0; i < 2; i++) {
		audren_buffers[i] = {};
		audren_buffers[i].data_raw = audren_pool_ptr;
		audren_buffers[i].size = audren_buffer_size * 2;
		audren_buffers[i].start_sample_offset = i * buffer_size;
		audren_buffers[i].end_sample_offset = audren_buffers[i].start_sample_offset + buffer_size;
	}

	int mpid = audrvMemPoolAdd(&audren_driver, audren_pool_ptr, audren_pool_size);
	audrvMemPoolAttach(&audren_driver, mpid);

	static const u8 sink_channels[] = { 0, 1 };
	audrvDeviceSinkAdd(&audren_driver, AUDREN_DEFAULT_DEVICE_NAME, 2, sink_channels);

	audrvUpdate(&audren_driver);
	res = audrenStartAudioRenderer();
	ERR_FAIL_COND_V_MSG(R_FAILED(res), ERR_CANT_OPEN, "audrenStartAudioRenderer failed.");

	audrvVoiceInit(&audren_driver, 0, channels, PcmFormat_Int16, mix_rate);
	audrvVoiceSetDestinationMix(&audren_driver, 0, AUDREN_FINAL_MIX_ID);
	audrvVoiceSetMixFactor(&audren_driver, 0, 1.0f, 0, 0);
	audrvVoiceSetMixFactor(&audren_driver, 0, 0.0f, 0, 1);
	audrvVoiceSetMixFactor(&audren_driver, 0, 0.0f, 1, 0);
	audrvVoiceSetMixFactor(&audren_driver, 0, 1.0f, 1, 1);

	return OK;
}

Error AudioDriverSwitch::init() {
	Error err = init_device();
	if (err == OK) {
		thread.start(AudioDriverSwitch::thread_func, this);
	}
	return err;
}

void AudioDriverSwitch::thread_func(void *p_udata) {
	AudioDriverSwitch *ad = (AudioDriverSwitch *)p_udata;

	// High priority is right for an audio thread, but Horizon threads
	// contend per-core: at 0x2B this thread outranks the main thread (0x2C)
	// and heavy mixing (many MP3 voices + bus effects) starves it if they
	// share a core. Pin the mixer to core 2, away from the main thread.
	svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
	svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, (u64)1 << 2);

	while (!ad->exit_thread.is_set()) {
		// Mix the next block under the driver lock (this is the only part
		// that touches state shared with the audio server / main thread).
		ad->lock();
		ad->start_counting_ticks();
		if (!ad->active.is_set()) {
			memset(ad->samples_out.ptrw(), 0, ad->audren_buffer_size);
		} else {
			ad->audio_server_process(ad->buffer_size, ad->samples_in.ptrw());
			for (unsigned int i = 0; i < ad->buffer_size * ad->channels; i++) {
				ad->samples_out.write[i] = ad->samples_in[i] >> 16;
			}
		}
		ad->stop_counting_ticks();
		ad->unlock();

		// Wait for a free hardware buffer WITHOUT holding the lock; the
		// audren driver struct is only ever touched from this thread.
		int free_buffer = -1;
		while (free_buffer < 0 && !ad->exit_thread.is_set()) {
			audrvUpdate(&ad->audren_driver);
			for (int i = 0; i < 2; i++) {
				if (ad->audren_buffers[i].state == AudioDriverWaveBufState_Free || ad->audren_buffers[i].state == AudioDriverWaveBufState_Done) {
					free_buffer = i;
					break;
				}
			}
			if (free_buffer < 0) {
				audrenWaitFrame(); // Blocks until the next 5 ms audio frame.
			}
		}
		if (free_buffer < 0) {
			break; // Exiting.
		}

		uint8_t *ptr = (uint8_t *)ad->audren_pool_ptr + (free_buffer * ad->audren_buffer_size);
		memcpy(ptr, ad->samples_out.ptr(), ad->audren_buffer_size);
		armDCacheFlush(ptr, ad->audren_buffer_size);
		audrvVoiceAddWaveBuf(&ad->audren_driver, 0, &ad->audren_buffers[free_buffer]);
		if (!audrvVoiceIsPlaying(&ad->audren_driver, 0)) {
			audrvVoiceStart(&ad->audren_driver, 0);
		}
		audrvUpdate(&ad->audren_driver);
	}
}

void AudioDriverSwitch::start() {
	active.set();
}

int AudioDriverSwitch::get_mix_rate() const {
	return mix_rate;
}

AudioDriver::SpeakerMode AudioDriverSwitch::get_speaker_mode() const {
	return speaker_mode;
}

void AudioDriverSwitch::lock() {
	mutex.lock();
}

void AudioDriverSwitch::unlock() {
	mutex.unlock();
}

void AudioDriverSwitch::finish() {
	exit_thread.set();
	if (thread.is_started()) {
		thread.wait_to_finish();
	}

	audrvClose(&audren_driver);
	audrenExit();

	if (audren_pool_ptr) {
		free(audren_pool_ptr);
		audren_pool_ptr = nullptr;
	}
}
