#include "midiIn.h"

#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <alsa/asoundlib.h>
#include <poll.h>

#include "juce_audio_basics/midi/juce_MidiDataConcatenator.h"

namespace linuxTouch
{
	namespace
	{
		struct Port
		{
			snd_rawmidi_t* handle = nullptr;
			juce::MidiDataConcatenator parser{2048};

			~Port()
			{
				if(handle)
					snd_rawmidi_close(handle);
			}
		};

		// what juce::MidiDataConcatenator calls
		struct Receiver
		{
			const MidiIn::Callback& callback;

			void handleIncomingMidiMessage(void*, const juce::MidiMessage& _message) const { callback(_message); }
			void handlePartialSysexMessage(void*, const juce::uint8*, int, double) const {}
		};

		std::vector<std::string> findPorts()
		{
			std::vector<std::string> result;

			for(int card = -1; snd_card_next(&card) == 0 && card >= 0;)
			{
				snd_ctl_t* ctl = nullptr;
				const auto name = "hw:" + std::to_string(card);
				if(snd_ctl_open(&ctl, name.c_str(), 0) < 0)
					continue;
				for(int device = -1; snd_ctl_rawmidi_next_device(ctl, &device) == 0 && device >= 0;)
					result.push_back(name + ',' + std::to_string(device));
				snd_ctl_close(ctl);
			}
			return result;
		}
	}

	MidiIn::MidiIn(Callback _callback) : m_callback(std::move(_callback)), m_thread([this] { threadFunc(); })
	{
	}

	MidiIn::~MidiIn()
	{
		m_exit = true;
		m_thread.join();
	}

	void MidiIn::threadFunc()
	{
		using Clock = std::chrono::steady_clock;

		std::map<std::string, std::unique_ptr<Port>> ports;
		auto nextScan = Clock::now();

		while(!m_exit)
		{
			if(Clock::now() >= nextScan)
			{
				nextScan = Clock::now() + std::chrono::seconds(1);

				for(const auto& name : findPorts())
				{
					if(ports.count(name))
						continue;
					auto port = std::make_unique<Port>();
					if(snd_rawmidi_open(&port->handle, nullptr, name.c_str(), SND_RAWMIDI_NONBLOCK) < 0)
					{
						port->handle = nullptr;		// an output only, or in use
						continue;
					}
					fprintf(stderr, "MIDI input %s opened\n", name.c_str());
					ports.emplace(name, std::move(port));
				}
				m_portCount = static_cast<int>(ports.size());
			}

			std::vector<pollfd> fds;
			for(const auto& [name, port] : ports)
			{
				const auto first = fds.size();
				const auto count = snd_rawmidi_poll_descriptors_count(port->handle);
				fds.resize(first + static_cast<size_t>(count));
				snd_rawmidi_poll_descriptors(port->handle, fds.data() + first, static_cast<unsigned int>(count));
			}

			poll(fds.data(), fds.size(), 200);

			for(auto it = ports.begin(); it != ports.end();)
			{
				uint8_t buffer[256];
				const auto count = snd_rawmidi_read(it->second->handle, buffer, sizeof(buffer));

				if(count > 0)
				{
					Receiver receiver{m_callback};
					it->second->parser.pushMidiData(buffer, static_cast<int>(count),
													juce::Time::getMillisecondCounterHiRes() * 0.001,
													static_cast<void*>(nullptr), receiver);
				}

				if(count < 0 && count != -EAGAIN)
				{
					fprintf(stderr, "MIDI input %s closed\n", it->first.c_str());
					it = ports.erase(it);
				}
				else
				{
					++it;
				}
			}
		}
	}
}
