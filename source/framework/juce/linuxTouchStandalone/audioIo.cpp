#include "audioIo.h"

#include "scheduling.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>

#include <alsa/asoundlib.h>
#include <dirent.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

namespace linuxTouch
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		using namespace std::chrono_literals;

		constexpr int g_channels = 2;
		constexpr int g_maxBlock = 2048;
		constexpr int g_pipeWireRate = 48000;

		// A card, a hub or a busy phone whose timing the buffer does not cover: that many dropouts within this time add
		// a block to the output buffer. Kept until the program ends
		constexpr size_t g_growAfterDropouts = 2;
		constexpr auto g_growTime = 30s;
		constexpr int g_maxPeriods = 8;

		// While the DSPs boot some blocks take far too long, whatever the card and its buffer are. Not counted
		constexpr auto g_bootTime = 5s;

		struct Pcm
		{
			snd_pcm_t* handle = nullptr;
			unsigned int rate = 0;
			unsigned int channels = 0;
			snd_pcm_uframes_t period = 0;
			snd_pcm_uframes_t bufferSize = 0;
			snd_pcm_format_t format = SND_PCM_FORMAT_UNKNOWN;
			std::vector<uint8_t> buffer;

			~Pcm()
			{
				if(handle)
					snd_pcm_close(handle);
			}

			size_t bytesPerSample() const { return static_cast<size_t>(snd_pcm_format_physical_width(format)) / 8; }

			// Ask for both directions before either is set up: setting one to a rate the other one cannot do can tie
			// the device to that rate until it is closed, and then no other rate works either
			bool supportsRate(const unsigned int _rate) const
			{
				snd_pcm_hw_params_t* hw;
				snd_pcm_hw_params_alloca(&hw);
				return snd_pcm_hw_params_any(handle, hw) >= 0 && snd_pcm_hw_params_test_rate(handle, hw, _rate, 0) == 0;
			}

			int configure(const unsigned int _rate, const snd_pcm_uframes_t _period, const int _periods)
			{
				snd_pcm_hw_params_t* hw;
				snd_pcm_hw_params_alloca(&hw);

				int e = snd_pcm_hw_params_any(handle, hw);
				if(e < 0)
					return e;
				if((e = snd_pcm_hw_params_set_access(handle, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
					return e;

				e = -EINVAL;
				for (const auto f :
					 {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_3LE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S16_LE})
				{
					if(snd_pcm_hw_params_test_format(handle, hw, f) != 0)
						continue;
					format = f;
					e = snd_pcm_hw_params_set_format(handle, hw, f);
					break;
				}
				if(e < 0)
					return e;

				if((e = snd_pcm_hw_params_set_rate_resample(handle, hw, 0)) < 0)
					return e;
				if((e = snd_pcm_hw_params_set_rate(handle, hw, _rate, 0)) < 0)
					return e;
				channels = g_channels;
				if((e = snd_pcm_hw_params_set_channels_near(handle, hw, &channels)) < 0)
					return e;
				period = _period;
				if((e = snd_pcm_hw_params_set_period_size_near(handle, hw, &period, nullptr)) < 0)
					return e;
				bufferSize = period * static_cast<snd_pcm_uframes_t>(_periods);
				if((e = snd_pcm_hw_params_set_buffer_size_near(handle, hw, &bufferSize)) < 0)
					return e;
				if((e = snd_pcm_hw_params(handle, hw)) < 0)
					return e;
				rate = _rate;

				snd_pcm_sw_params_t* sw;
				snd_pcm_sw_params_alloca(&sw);
				snd_pcm_sw_params_current(handle, sw);
				snd_pcm_sw_params_set_start_threshold(handle, sw, bufferSize * 4); // started by hand, after filling it
				snd_pcm_sw_params_set_avail_min(handle, sw, period);
				if((e = snd_pcm_sw_params(handle, sw)) < 0)
					return e;

				buffer.assign(static_cast<size_t>(std::max(period, bufferSize)) * channels * bytesPerSample(), 0);
				return 0;
			}

			float read(const size_t _frame, const unsigned int _channel) const
			{
				const auto* p = &buffer[(_frame * channels + _channel) * bytesPerSample()];

				if(format == SND_PCM_FORMAT_S16_LE)
					return static_cast<float>(static_cast<int16_t>(p[0] | (p[1] << 8))) / 32768.0f;

				// 24 bits are in the lower three bytes, in both forms
				const auto o = format == SND_PCM_FORMAT_S32_LE ? 1 : 0;
				const auto v = (static_cast<uint32_t>(p[o]) << 8) | (static_cast<uint32_t>(p[o + 1]) << 16) |
					(static_cast<uint32_t>(p[o + 2]) << 24);
				return static_cast<float>(static_cast<int32_t>(v)) / 2147483648.0f;
			}

			void write(const size_t _frame, const unsigned int _channel, const float _value)
			{
				auto* p = &buffer[(_frame * channels + _channel) * bytesPerSample()];
				const auto value = std::clamp(_value, -1.0f, 1.0f);

				if(format == SND_PCM_FORMAT_S16_LE)
				{
					const auto v = static_cast<int32_t>(std::lrintf(value * 32767.0f));
					p[0] = static_cast<uint8_t>(v);
					p[1] = static_cast<uint8_t>(v >> 8);
					return;
				}

				const auto v = static_cast<int32_t>(std::lrintf(value * 8388607.0f));

				if(format == SND_PCM_FORMAT_S32_LE)
				{
					const auto v32 = static_cast<uint32_t>(v) << 8;
					memcpy(p, &v32, sizeof(v32));
					return;
				}

				p[0] = static_cast<uint8_t>(v);
				p[1] = static_cast<uint8_t>(v >> 8);
				p[2] = static_cast<uint8_t>(v >> 16);
				if(bytesPerSample() == 4)
					p[3] = static_cast<uint8_t>(v >> 24);
			}
		};

		// The sound server opens every new card too. With this it lets go and stays away as long as the object exists
		class CardReservation
		{
		public:
			explicit CardReservation(const int _card)
			{
				if(_card < 0 || sd_bus_open_user(&m_bus) < 0)
					return;

				const auto name = "org.freedesktop.ReserveDevice1.Audio" + std::to_string(_card);
				const auto path = "/org/freedesktop/ReserveDevice1/Audio" + std::to_string(_card);

				if(sd_bus_request_name(m_bus, name.c_str(), 0) >= 0)
					return;

				sd_bus_call_method(m_bus, name.c_str(), path.c_str(), "org.freedesktop.ReserveDevice1",
								   "RequestRelease", nullptr, nullptr, "i", INT_MAX);
				sd_bus_request_name(m_bus, name.c_str(), SD_BUS_NAME_REPLACE_EXISTING);
			}
			~CardReservation()
			{
				sd_bus_flush_close_unref(m_bus);
			}

			CardReservation(const CardReservation&) = delete;
			CardReservation& operator = (const CardReservation&) = delete;

		private:
			sd_bus* m_bus = nullptr;
		};

		int getCardIndex(const std::string& _hw)
		{
			const auto begin = _hw.find(':') + 1;
			return snd_card_get_index(_hw.substr(begin, _hw.find(',') - begin).c_str()); // takes a number or an id
		}

		std::string getCardName(const int _index, const std::string& _default)
		{
			char* name = nullptr;
			std::string result = snd_card_get_name(_index, &name) == 0 && name ? name : _default;
			free(name);
			return result;
		}
	}

	// ----------------------------------------------------------------------------------------------- PipeWire

	struct AudioIo::PipeWire
	{
		explicit PipeWire(AudioIo& _io) :
			m_io(_io), m_silence(g_maxBlock, 0.0f), m_left(g_maxBlock), m_right(g_maxBlock)
		{
			m_events.version = PW_VERSION_STREAM_EVENTS;
			m_events.process = [](void* _this) { static_cast<PipeWire*>(_this)->process(); };
		}

		~PipeWire()
		{
			if(m_loop)
				pw_thread_loop_stop(m_loop);
			if(m_stream)
				pw_stream_destroy(m_stream);
			if(m_loop)
				pw_thread_loop_destroy(m_loop);
		}

		PipeWire(const PipeWire&) = delete;
		PipeWire& operator = (const PipeWire&) = delete;

		bool start()
		{
			m_loop = pw_thread_loop_new("audio", nullptr);
			if(!m_loop)
				return false;

			const auto latency = std::to_string(m_io.m_config.speaker) + '/' + std::to_string(g_pipeWireRate);

			auto* properties =
				pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE,
								  "Production", PW_KEY_APP_NAME, m_io.m_appName.c_str(), PW_KEY_NODE_NAME,
								  m_io.m_appName.c_str(), PW_KEY_NODE_LATENCY, latency.c_str(), nullptr);

			pw_thread_loop_lock(m_loop);
			m_stream = pw_stream_new_simple(pw_thread_loop_get_loop(m_loop), m_io.m_appName.c_str(), properties,
											&m_events, this);

			uint8_t data[1024];
			spa_pod_builder builder = SPA_POD_BUILDER_INIT(data, sizeof(data));
			spa_audio_info_raw info{};
			info.format = SPA_AUDIO_FORMAT_F32;
			info.rate = g_pipeWireRate;
			info.channels = g_channels;
			info.position[0] = SPA_AUDIO_CHANNEL_FL;
			info.position[1] = SPA_AUDIO_CHANNEL_FR;
			const spa_pod* params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};

			const auto ok = m_stream &&
				pw_stream_connect(m_stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
								  static_cast<pw_stream_flags>(PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS |
															   PW_STREAM_FLAG_RT_PROCESS),
								  params, 1) >= 0;

			pw_thread_loop_unlock(m_loop);
			return ok && pw_thread_loop_start(m_loop) >= 0;
		}

	private:
		void process()
		{
			if(!m_threadReady)
			{
				// PipeWire made the thread real-time already, it still may be on a slow core
				m_threadReady = true;
				std::string how;
				setupAudioThread(how);
			}

			// a cycle this stream was not ready for is a gap, nothing else tells: the clock went on by more than the
			// last block
			pw_time now{};
			if(pw_stream_get_time_n(m_stream, &now, sizeof(now)) == 0 && now.rate.denom)
			{
				const auto ticks = now.ticks * now.rate.num * g_pipeWireRate / now.rate.denom;
				if(m_lastTicks && ticks > m_lastTicks + static_cast<uint64_t>(m_lastFrames) * 3 / 2)
					m_io.addDropout();
				m_lastTicks = ticks;
			}

			auto* b = pw_stream_dequeue_buffer(m_stream);
			if(!b)
				return;

			auto& d = b->buffer->datas[0];
			if(auto* out = static_cast<float*>(d.data))
			{
				auto frames = static_cast<int>(d.maxsize / (g_channels * sizeof(float)));
				if(b->requested)
					frames = std::min(frames, static_cast<int>(b->requested));
				m_lastFrames = frames;

				// PipeWire decides about the size, the synth was prepared for the one that was asked for
				const auto maxBlock = std::min(m_io.m_config.speaker, g_maxBlock);

				for(int done = 0; done < frames;)
				{
					const auto count = std::min(frames - done, maxBlock);
					const float* inputs[] = {m_silence.data(), m_silence.data()};
					float* outputs[] = {m_left.data(), m_right.data()};

					m_io.render(inputs, outputs, count, g_pipeWireRate);

					for(int i=0; i<count; ++i)
					{
						*out++ = std::clamp(m_left[i], -1.0f, 1.0f);
						*out++ = std::clamp(m_right[i], -1.0f, 1.0f);
					}
					done += count;
				}

				d.chunk->offset = 0;
				d.chunk->stride = g_channels * sizeof(float);
				d.chunk->size = static_cast<uint32_t>(frames) * g_channels * sizeof(float);
			}
			pw_stream_queue_buffer(m_stream, b);
		}

		AudioIo& m_io;
		pw_thread_loop* m_loop = nullptr;
		pw_stream* m_stream = nullptr;
		pw_stream_events m_events{};
		bool m_threadReady = false;
		uint64_t m_lastTicks = 0;
		int m_lastFrames = 0;
		const std::vector<float> m_silence;
		std::vector<float> m_left;
		std::vector<float> m_right;
	};

	// ----------------------------------------------------------------------------------------------- ALSA

	std::vector<AudioIo::Card> AudioIo::getUsbCards()
	{
		std::vector<Card> result;

		for(int index = -1; snd_card_next(&index) == 0 && index >= 0;)
		{
			const auto root = "/proc/asound/card" + std::to_string(index);
			if(access((root + "/usbid").c_str(), F_OK) != 0)
				continue;

			// a MIDI keyboard is a "card" too, it has no output
			int device = -1;
			if(auto* dir = opendir(root.c_str()))
			{
				while(const auto* entry = readdir(dir))
				{
					int n = -1;
					char direction = 0;
					if (sscanf(entry->d_name, "pcm%d%c", &n, &direction) == 2 && direction == 'p' &&
						(device < 0 || n < device))
						device = n;
				}
				closedir(dir);
			}
			if(device < 0)
				continue;

			std::string id;
			std::ifstream(root + "/id") >> id;
			result.push_back({"hw:" + (id.empty() ? std::to_string(index) : id) + ',' + std::to_string(device),
							  getCardName(index, "USB audio")});
		}
		return result;
	}

	std::string AudioIo::pickCard(std::string& _name) const
	{
		if(m_config.device == "pipewire")
			return {};

		if(m_config.device == "auto")
		{
			const auto cards = getUsbCards();
			if(cards.empty())
				return {};
			_name = cards.front().name;
			return cards.front().hw;
		}

		if(m_config.device.find(':') == std::string::npos)
			return {};
		const auto index = getCardIndex(m_config.device);
		if(index < 0)
			return {};		// not plugged in
		_name = getCardName(index, m_config.device);
		return m_config.device;
	}

	bool AudioIo::runAlsa(const std::string& _hw, const std::string& _name)
	{
		const CardReservation reservation(getCardIndex(_hw));

		auto fail = [&](const std::string& _what, const int _error)
		{
			const auto message = _name + ": " + _what + ": " + snd_strerror(_error);
			fprintf(stderr, "%s\n", message.c_str());
			const std::lock_guard lock(m_mutex);
			m_status.error = message;
			return false;
		};

		Pcm play, capture;
		int e = -EBUSY;

		// the sound server may still look at a card that was just plugged in
		for(int i=0; i<40 && !m_exit && !m_reopen; ++i)
		{
			e = snd_pcm_open(&play.handle, _hw.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK);
			if(e != -EBUSY && e != -EAGAIN)
				break;
			std::this_thread::sleep_for(200ms);
		}
		if(e < 0)
		{
			play.handle = nullptr;
			return fail("unable to open the output", e);
		}
		snd_pcm_nonblock(play.handle, 0);

		if(snd_pcm_open(&capture.handle, _hw.c_str(), SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK) < 0)
			capture.handle = nullptr;		// a headphone adapter for example
		else
			snd_pcm_nonblock(capture.handle, 0);

		e = -EINVAL;
		for(const auto rate : {static_cast<unsigned int>(m_config.rate), 44100u, 48000u, 88200u, 96000u})
		{
			if(!play.supportsRate(rate) || (capture.handle && !capture.supportsRate(rate)))
				continue;
			e = play.configure(rate, static_cast<snd_pcm_uframes_t>(m_config.period), m_periods);
			if(e < 0)
				continue;
			// the input is read as soon as there is a block, its buffer is only a safety margin
			if(!capture.handle || (e = capture.configure(rate, play.period, std::max(m_periods, 4))) >= 0)
				break;
		}
		if(e < 0)
			return fail("no usable format", e);
		if(capture.handle && capture.period != play.period)
			return fail("input and output have different block sizes", -EINVAL);

		const auto frames = static_cast<int>(play.period);
		if(frames > g_maxBlock)
			return fail("blocks are too large", -EINVAL);

		const bool linked = capture.handle && snd_pcm_link(capture.handle, play.handle) == 0;

		m_prepare(static_cast<int>(play.rate), frames);

		{
			const std::lock_guard lock(m_mutex);
			m_status.usb = true;
			m_status.name = _name;
			m_status.rate = static_cast<int>(play.rate);
			m_status.period = frames;
			m_status.periods = static_cast<int>(play.bufferSize / play.period);
			m_status.error.clear();
		}

		std::string how;
		setupAudioThread(how);
		const ClockFloor clock;

		fprintf(
			stderr,
			"ALSA %s (%s): %u Hz, %d x %d frames, in %u channels %s, out %u channels %s, %s, %s, minimum clock %s\n",
			_hw.c_str(), _name.c_str(), play.rate, frames, static_cast<int>(play.bufferSize / play.period),
			capture.channels, capture.handle ? snd_pcm_format_name(capture.format) : "-", play.channels,
			snd_pcm_format_name(play.format), linked ? "linked" : "not linked", how.c_str(),
			clock.isActive() ? "raised" : "unchanged");

		std::array<std::vector<float>, g_channels> in, out;
		for(auto& b : in)
			b.assign(static_cast<size_t>(frames), 0.0f);
		for(auto& b : out)
			b.assign(static_cast<size_t>(frames), 0.0f);

		auto start = [&]() -> int
		{
			snd_pcm_drop(play.handle);
			if(capture.handle)
				snd_pcm_drop(capture.handle);

			int r = snd_pcm_prepare(play.handle);
			if(r < 0)
				return r;
			// Also if linked. With only the output prepared, every restart after a dropout ran into the next one at
			// once: on ARM alsa-lib keeps its own copy of the read position and only a call on this handle resets it
			if(capture.handle && (r = snd_pcm_prepare(capture.handle)) < 0)
				return r;

			snd_pcm_format_set_silence(play.format, play.buffer.data(),
									   static_cast<unsigned int>(play.bufferSize) * play.channels);
			const auto written = snd_pcm_writei(play.handle, play.buffer.data(), play.bufferSize);
			if(written < 0)
				return static_cast<int>(written);
			if((r = snd_pcm_start(capture.handle ? capture.handle : play.handle)) < 0)
				return r;
			return capture.handle && !linked ? snd_pcm_start(play.handle) : 0;
		};

		std::vector<Clock::time_point> dropouts;
		int error = start();
		int failures = 0;

		while(!m_exit && !m_reopen)
		{
			if(error < 0)
			{
				// a dropout: start over. Anything that does not go away means that the card is gone
				if(error == -ENODEV || error == -ENOTTY || error == -EBADFD || ++failures > 20)
					break;

				const auto now = Clock::now();
				dropouts.erase(
					std::remove_if(dropouts.begin(), dropouts.end(),
								   [&](const auto& _t) { return now - _t > g_growTime; }),
					dropouts.end());
				if(addDropout())
					dropouts.push_back(now);

				if(dropouts.size() >= g_growAfterDropouts && m_periods < g_maxPeriods)
				{
					++m_periods;
					fprintf(stderr, "%zu dropouts within %d seconds, buffer grows to %d blocks\n", dropouts.size(),
							static_cast<int>(g_growTime.count()), m_periods);
					break;		// threadFunc() opens the card again
				}

				if(failures > 1)
					std::this_thread::sleep_for(5ms);
				if((error = start()) < 0)
					std::this_thread::sleep_for(50ms);
				continue;
			}

			if(capture.handle)
			{
				const auto ready = snd_pcm_wait(capture.handle, 500);
				if(ready <= 0)
				{
					error = ready < 0 ? ready : -EPIPE;
					continue;
				}
				const auto count =
					snd_pcm_readi(capture.handle, capture.buffer.data(), static_cast<snd_pcm_uframes_t>(frames));
				if(count != frames)
				{
					error = count < 0 ? static_cast<int>(count) : -EPIPE;
					continue;
				}
				for(unsigned int c=0; c<g_channels; ++c)
				{
					// a mono input goes into both
					const auto source = std::min(c, capture.channels - 1);
					for(size_t i=0; i<static_cast<size_t>(frames); ++i)
						in[c][i] = capture.read(i, source);
				}
			}

			const float* inputs[] = {in[0].data(), in[1].data()};
			float* outputs[] = {out[0].data(), out[1].data()};

			render(inputs, outputs, frames, static_cast<int>(play.rate));

			for(unsigned int c=0; c<play.channels; ++c)
			{
				for(size_t i=0; i<static_cast<size_t>(frames); ++i)
					play.write(i, c, c < g_channels ? out[c][i] : 0.0f);
			}

			const auto written =
				snd_pcm_writei(play.handle, play.buffer.data(), static_cast<snd_pcm_uframes_t>(frames));
			if(written != frames)
			{
				error = written < 0 ? static_cast<int>(written) : -EPIPE;
				continue;
			}
			failures = 0;
		}

		if(linked)
			snd_pcm_unlink(capture.handle);

		fprintf(stderr, "ALSA %s closed%s%s\n", _hw.c_str(), error < 0 ? ": " : "",
				error < 0 ? snd_strerror(error) : "");
		return true;
	}

	// ----------------------------------------------------------------------------------------------- both

	AudioIo::AudioIo(Config _config, std::string _appName, Prepare _prepare, Process _process)
		: m_appName(std::move(_appName))
		, m_prepare(std::move(_prepare))
		, m_process(std::move(_process))
		, m_requested(_config)
		, m_config(std::move(_config))
		, m_periods(m_config.periods)
	{
		pw_init(nullptr, nullptr);
		m_thread = std::thread([this] { threadFunc(); });
	}

	bool AudioIo::addDropout()
	{
		if(Clock::now() - m_start < g_bootTime)
			return false;
		m_dropouts.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

	AudioIo::~AudioIo()
	{
		m_exit = true;
		m_thread.join();
	}

	void AudioIo::threadFunc()
	{
		ClockFloor::restoreStale();

		std::string failed;		// a card that could not be opened is left alone until it is unplugged

		while(!m_exit)
		{
			if(m_reopen.exchange(false))
			{
				const std::lock_guard lock(m_mutex);
				m_config = m_requested;
				m_periods = m_config.periods;
				m_status.error.clear();
				failed.clear();
			}

			std::string name;
			const auto hw = pickCard(name);
			if(hw.empty())
				failed.clear();

			if(!hw.empty() && hw != failed)
			{
				// a thread of its own, being real-time ends with it
				auto result = std::async(std::launch::async, [&] { return runAlsa(hw, name); });
				while(result.wait_for(250ms) != std::future_status::ready)
					maintainThreads(true);
				if(!result.get())
					failed = hw;
				const std::lock_guard lock(m_mutex);
				m_status.usb = false;
				continue;
			}

			// no card (that works), use PipeWire until there is one
			m_prepare(g_pipeWireRate, m_config.speaker);

			// before the first block: at the lowest clock the DSPs never catch up
			const ClockFloor clock;
			PipeWire pipeWire(*this);
			const auto running = pipeWire.start();
			{
				const std::lock_guard lock(m_mutex);
				m_status.usb = false;
				m_status.name = running ? "PipeWire" : "";
				m_status.rate = g_pipeWireRate;
				m_status.period = m_config.speaker;
				m_status.periods = 1;
				if(!running)
					m_status.error = "PipeWire is not running";
				else if(failed.empty())
					m_status.error.clear();
			}
			fprintf(stderr, "%s, minimum clock %s\n", running ? "PipeWire playback" : "PipeWire is not running",
					clock.isActive() ? "raised" : "unchanged");

			for(int i=0; !m_exit && !m_reopen; ++i)
			{
				std::this_thread::sleep_for(250ms);
				maintainThreads(true);

				const auto current = pickCard(name);
				if(current.empty())
					failed.clear();
				if(!current.empty() && current != failed)
					break;
				if(!running && i > 20)
					break;		// try again
			}
		}
	}

	void AudioIo::render(const float* const* _inputs, float* const* _outputs, const int _frames, const int _samplerate)
	{
		const auto begin = Clock::now();
		m_process(_inputs, _outputs, _frames);
		const auto load = std::chrono::duration<float>(Clock::now() - begin).count() * static_cast<float>(_samplerate) /
			static_cast<float>(_frames);

		m_peak = std::max(m_peak, load);
		m_peakFrames += _frames;
		if(m_peakFrames < _samplerate)
			return;
		m_load.store(m_peak, std::memory_order_relaxed);
		m_peak = 0.0f;
		m_peakFrames = 0;
	}

	void AudioIo::setConfig(const Config& _config)
	{
		{
			const std::lock_guard lock(m_mutex);
			m_requested = _config;
		}
		m_reopen = true;
	}

	AudioIo::Config AudioIo::getConfig() const
	{
		const std::lock_guard lock(m_mutex);
		return m_requested;
	}

	AudioIo::Status AudioIo::getStatus() const
	{
		const std::lock_guard lock(m_mutex);
		auto status = m_status;
		status.load = m_load.load(std::memory_order_relaxed);
		status.dropouts = m_dropouts.load(std::memory_order_relaxed);
		return status;
	}
}
