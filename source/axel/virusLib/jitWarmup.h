#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace virusLib
{
	class DspSingle;

	// Compiles the code of a DSP before it is needed.
	//
	// The JIT compiles a piece of firmware when it runs for the first time. The first chord after a start needs several
	// hundred pieces at once, a sound with another oscillator, filter or effect some dozens more. The DSP stands still
	// meanwhile, for longer than the audio buffer of a small device lasts.
	//
	// This remembers in a file which addresses were compiled, for each mode of the DSP, and compiles all of them right
	// after the firmware has booted, in the same order. A sound that was played once does not need the JIT in later
	// sessions. Nothing is executed and no compiled code is stored: the file can be deleted, and an entry whose code is
	// not in memory is skipped
	class JitWarmup
	{
	public:
		// Before the DSP boots. The file is read, if there is one, and what the JIT compiles from now on is remembered
		JitWarmup(DspSingle& _dsp, std::string _filename);

		// After the DSP thread stopped. Writes the file if there is something new
		~JitWarmup();

		JitWarmup(const JitWarmup&) = delete;
		JitWarmup& operator = (const JitWarmup&) = delete;

		// Compiles what is known from earlier sessions. On the DSP thread
		void compile();

	private:
		struct Entry
		{
			uint32_t mode;			// of the DSP
			uint32_t pc;
			uint32_t hash;			// of the code at the address
		};

		void onCompile(uint32_t _pc);
		bool add(const Entry& _entry);
		uint32_t calcHash(uint32_t _pc) const;
		bool setMode(uint32_t _mode) const;
		bool compile(uint32_t _pc) const;

		void load();
		void save();
		void threadFunc();

		DspSingle& m_dsp;
		const std::string m_filename;

		std::mutex m_mutex;
		std::condition_variable m_cv;
		std::vector<Entry> m_entries;					// guarded by m_mutex. In the order they were compiled
		std::unordered_map<uint64_t, size_t> m_index;	// guarded by m_mutex. Mode and address to index in m_entries
		bool m_changed = false;							// guarded by m_mutex
		bool m_exit = false;							// guarded by m_mutex

		std::thread m_thread;
	};
}
