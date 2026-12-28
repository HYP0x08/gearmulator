#pragma once

#include <atomic>
#include <functional>
#include <thread>

#include "juce_audio_basics/juce_audio_basics.h"

namespace linuxTouch
{
	// Every raw MIDI input of the system, opened as it is plugged in. The MIDI input of JUCE needs the ALSA sequencer,
	// which kernels of phones are built without (CONFIG_SND_SEQUENCER), so no keyboard ever shows up there
	class MidiIn
	{
	public:
		using Callback = std::function<void(const juce::MidiMessage&)>;

		explicit MidiIn(Callback _callback);
		~MidiIn();

		int getPortCount() const { return m_portCount; }

	private:
		void threadFunc();

		Callback m_callback;
		std::atomic<bool> m_exit{false};
		std::atomic<int> m_portCount{0};
		std::thread m_thread;
	};
}
