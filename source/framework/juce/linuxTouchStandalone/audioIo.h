#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace linuxTouch
{
	// Audio for a phone with a USB sound card on its USB-C port. A sound card is opened directly through ALSA, full
	// duplex, as soon as it is plugged in. Without one the output goes to PipeWire's default sink, the speaker or
	// Bluetooth, and the input is silent: the built-in microphone would howl. What is in use changes while running, the
	// synth keeps playing.
	//
	// Not the audio device manager of JUCE: it lists the ALSA devices once and never again, so a card plugged in later
	// does not show up, and it does not ask the sound server to let go of the card. Taken over from the Linux app of
	// KernAmp (vst/KernAmp/linux/AudioIo.*, GPLv3, same author).
	class AudioIo
	{
	public:
		struct Config
		{
			std::string device =
				"auto"; // auto = the first USB card, else PipeWire. Or hw:<card>[,<device>] or pipewire
			int rate = 44100;				// preferred rate of a sound card
			int period = 64;				// frames per block of a sound card
			// Output buffer of a sound card, in blocks. Covers interruptions of almost 6 ms: on the phone this was made
			// for, NetworkManager keeps a core for up to 4 ms at times, and the first notes of a new sound take as long
			int periods = 5;
			int speaker = 256;				// frames per block through PipeWire
		};

		struct Card
		{
			std::string hw;					// hw:<id>,<device>, the same after plugging it in again
			std::string name;
		};

		struct Status
		{
			bool usb = false;
			std::string name;
			std::string error;
			int rate = 0;
			int period = 0;
			int periods = 0;
			float load = 0.0f;				// longest block of the last second, 1 = as long as it lasts
			uint64_t dropouts = 0;
		};

		// Called before the first block and again for a new rate or block size, never while a block is processed
		using Prepare = std::function<void(int _samplerate, int _maxBlockSize)>;
		using Process = std::function<void(const float* const* _inputs, float* const* _outputs, int _frames)>;

		AudioIo(Config _config, std::string _appName, Prepare _prepare, Process _process);
		~AudioIo();

		// opens the audio again with these settings
		void setConfig(const Config& _config);
		Config getConfig() const;
		Status getStatus() const;

		static std::vector<Card> getUsbCards();

	private:
		struct PipeWire;

		void threadFunc();
		std::string pickCard(std::string& _name) const;
		bool runAlsa(const std::string& _hw, const std::string& _name);
		void render(const float* const* _inputs, float* const* _outputs, int _frames, int _samplerate);
		bool addDropout();

		const std::string m_appName;
		const Prepare m_prepare;
		const Process m_process;

		mutable std::mutex m_mutex;
		Config m_requested;					// guarded by m_mutex
		Status m_status;					// guarded by m_mutex

		Config m_config;					// only changed while no audio runs
		int m_periods;						// grows if the card needs it

		std::atomic<bool> m_exit{false};
		std::atomic<bool> m_reopen{false};
		std::atomic<uint64_t> m_dropouts{0};
		const std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
		std::atomic<float> m_load{0.0f};
		float m_peak = 0.0f;				// audio thread
		int m_peakFrames = 0;				// audio thread

		std::thread m_thread;
	};
}
