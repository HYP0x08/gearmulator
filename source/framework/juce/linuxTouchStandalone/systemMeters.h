#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace linuxTouch
{
	// What a player wants to know about the phone while it is in front of its own displays: battery and load
	class SystemMeters
	{
	public:
		struct State
		{
			int battery = -1;		// percent, -1 without one
			bool charging = false;
			int cpu = 0;			// percent of all cores
			int dsp = 0;			// percent of one core, of the DSP thread that is busiest. 100 means dropouts
		};

		SystemMeters();

		// load is what it was since the last call
		State read();

	private:
		std::string m_battery;		// its folder

		uint64_t m_total = 0;
		uint64_t m_idle = 0;

		std::map<int, uint64_t> m_dspTimes;		// nanoseconds per thread
		uint64_t m_time = 0;
	};
}
