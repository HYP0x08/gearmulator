#include "systemMeters.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#include <dirent.h>

namespace linuxTouch
{
	namespace
	{
		std::string readLine(const std::string& _path)
		{
			std::string line;
			std::ifstream f(_path);
			std::getline(f, line);
			return line;
		}

		template<typename T> void forEachEntry(const char* _dir, const T& _func)
		{
			auto* dir = opendir(_dir);
			if(!dir)
				return;
			while(const auto* entry = readdir(dir))
			{
				if(entry->d_name[0] != '.')
					_func(std::string(entry->d_name));
			}
			closedir(dir);
		}
	}

	SystemMeters::SystemMeters()
	{
		constexpr auto root = "/sys/class/power_supply";

		forEachEntry(root, [&](const std::string& _name)
		{
			// a mouse or a keyboard also has one, those have the scope "Device"
			const auto path = std::string(root) + '/' + _name;
			if(readLine(path + "/type") == "Battery" && readLine(path + "/scope") != "Device")
				m_battery = path;
		});

		read();
	}

	SystemMeters::State SystemMeters::read()
	{
		State state;

		if(!m_battery.empty())
		{
			std::ifstream f(m_battery + "/capacity");
			if(int percent; f >> percent)
				state.battery = std::clamp(percent, 0, 100);

			const auto status = readLine(m_battery + "/status");
			state.charging = status == "Charging" || status == "Full";
		}

		{
			// user nice system idle iowait irq softirq steal
			std::ifstream f("/proc/stat");
			std::string name;
			f >> name;

			uint64_t total = 0, idle = 0;
			for(int i=0; i<8; ++i)
			{
				uint64_t v = 0;
				f >> v;
				total += v;
				if(i == 3 || i == 4)
					idle += v;
			}

			// the time of waiting may go backwards a bit
			if(total > m_total && idle >= m_idle)
				state.cpu = 100 - std::min(100, static_cast<int>((idle - m_idle) * 100 / (total - m_total)));
			m_total = total;
			m_idle = idle;
		}

		const auto now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
			std::chrono::steady_clock::now().time_since_epoch()).count());
		const auto elapsed = now - m_time;

		std::map<int, uint64_t> times;

		forEachEntry("/proc/self/task", [&](const std::string& _tid)
		{
			const auto path = "/proc/self/task/" + _tid;
			if(readLine(path + "/comm").compare(0, 4, "DSP ") != 0)		// see dsp56k::DSPThread::threadFunc
				return;

			std::ifstream f(path + "/schedstat");
			uint64_t time = 0;
			f >> time;

			const auto tid = std::stoi(_tid);
			times[tid] = time;

			const auto it = m_dspTimes.find(tid);
			if(it == m_dspTimes.end() || time <= it->second || !elapsed)
				return;

			const auto percent = std::min<uint64_t>(100, (time - it->second) * 100 / elapsed);
			state.dsp = std::max(state.dsp, static_cast<int>(percent));
		});

		m_dspTimes = std::move(times);
		m_time = now;

		return state;
	}
}
