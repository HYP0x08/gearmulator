#include "scheduling.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

namespace linuxTouch
{
	namespace
	{
		// Measured with the firmware's demo song at 64 frames per block, see README.md
		constexpr double g_clockShare = 0.65;

		// what rtkit allows at most
		constexpr rlim_t g_rtTimeHard = 200000;
		constexpr rlim_t g_rtTimeSoft = 100000;
		constexpr rlim_t g_rtTimeSoftAfterRestore = 180000;

		constexpr const char* g_cpuRoot = "/sys/devices/system/cpu/cpu";

		struct CorePlan
		{
			bool valid = false;
			cpu_set_t dsp{};
			cpu_set_t audio{};
			cpu_set_t others{};
			int floorCpu = -1;
		};

		CorePlan g_plan;

		long readLong(const std::string& _path)
		{
			std::ifstream f(_path);
			long v = 0;
			return f >> v ? v : 0;
		}

		bool writeLong(const std::string& _path, const long _value)
		{
			std::ofstream f(_path);
			f << _value << std::flush;
			return f.good();
		}

		pid_t currentThread()
		{
			return static_cast<pid_t>(syscall(SYS_gettid));
		}

		std::string clockNote()
		{
			const char* dir = getenv("XDG_RUNTIME_DIR");
			return std::string(dir ? dir : "/tmp") + "/tus-standalone.clock";
		}

		// A real-time thread that does not sleep for 200 ms is killed by the kernel and the program with it
		// (RLIMIT_RTTIME, which rtkit demands). At the soft limit there is a signal first: go back to normal
		// scheduling, which gives dropouts but keeps the program alive, and let maintainThreads() make the thread
		// real-time again. A DSP that boots or is too slow for a while runs into this. What to know about it:
		// - PipeWire sets both limits to 200 ms, so there would be no signal. limitRealtime() has to come after it did
		// - rtkit sets SCHED_RESET_ON_FORK, only a privileged process may clear it: plain SCHED_OTHER fails with EPERM
		// - the kernel moves the soft limit up by a second with each signal, it has to be set again every time
		// - the kernel's count only restarts when the thread sleeps and wakes up as a real-time thread, so a thread
		// that just
		//   became one again needs some room for the block it is in
		std::array<std::atomic<pid_t>, 8> g_demoted{};

		void limitRealtime(const rlim_t _soft)
		{
			rlimit limit{};
			if(prlimit(0, RLIMIT_RTTIME, nullptr, &limit) != 0)
				return;
			limit.rlim_max = std::min(limit.rlim_max, g_rtTimeHard);
			limit.rlim_cur = std::min(limit.rlim_max, _soft);
			prlimit(0, RLIMIT_RTTIME, &limit, nullptr);
		}

		void onCpuLimit(int)
		{
			const auto e = errno;
			const auto tid = currentThread();

			sched_param param{};
			syscall(SYS_sched_setscheduler, tid, SCHED_OTHER | SCHED_RESET_ON_FORK, &param);
			limitRealtime(g_rtTimeSoft);

			for(auto& d : g_demoted)
			{
				pid_t expected = 0;
				if(d.compare_exchange_strong(expected, tid))
					break;
			}
			errno = e;
		}

		bool isRealtime(const pid_t _tid)
		{
			const auto policy = sched_getscheduler(_tid);
			return policy >= 0 && (policy & ~SCHED_RESET_ON_FORK) != SCHED_OTHER;
		}

		bool isDemoted(const pid_t _tid)
		{
			return std::any_of(g_demoted.begin(), g_demoted.end(),
							   [_tid](const std::atomic<pid_t>& _d) { return _d == _tid; });
		}

		bool makeRealtime(const pid_t _tid, std::string& _how)
		{
			signal(SIGXCPU, onCpuLimit);
			limitRealtime(g_rtTimeSoft);

			sched_param param{};
			param.sched_priority = 70;
			if(sched_setscheduler(_tid, SCHED_FIFO | SCHED_RESET_ON_FORK, &param) == 0)
			{
				_how = "SCHED_FIFO 70";
				return true;
			}

			// not permitted for a normal user, but rtkit does it for programs in the user's session
			static constexpr const char* destination = "org.freedesktop.RealtimeKit1";
			static constexpr const char* object = "/org/freedesktop/RealtimeKit1";

			sd_bus* bus = nullptr;
			sd_bus_error error = SD_BUS_ERROR_NULL;
			uint32_t priority = 20;
			bool ok = false;

			if(sd_bus_open_system(&bus) >= 0)
			{
				int32_t maxPriority = 0;
				if (sd_bus_get_property_trivial(bus, destination, object, destination, "MaxRealtimePriority", nullptr,
												'i', &maxPriority) >= 0 &&
					maxPriority > 0)
					priority = static_cast<uint32_t>(maxPriority);

				ok = sd_bus_call_method(bus, destination, object, destination, "MakeThreadRealtime", &error, nullptr,
										"tu", static_cast<uint64_t>(_tid), priority) >= 0;
			}

			_how = ok ? "rtkit " + std::to_string(priority)
					  : std::string("not real-time: ") + (error.message ? error.message : "no rtkit");

			sd_bus_error_free(&error);
			sd_bus_flush_close_unref(bus);
			return ok;
		}

		// The kernel can run real-time threads at the full clock, but a phone may have switched that off to save power
		// (sched_util_clamp_min_rt_default). The governor then only sees how busy a thread was, and a DSP that suddenly
		// has more to do is late before the clock went up. Any program may ask for more for its own threads. glibc has
		// no function for this
		bool requestFullClock(const pid_t _tid)
		{
			struct
			{
				uint32_t size, policy;
				uint64_t flags;
				int32_t nice;
				uint32_t priority;
				uint64_t runtime, deadline, period;
				uint32_t utilMin, utilMax;
			} attributes{};

			attributes.size = 56;							// SCHED_ATTR_SIZE_VER1
			attributes.flags = 0x08 | 0x10 | 0x20;			// keep policy and parameters, set utilMin
			attributes.utilMin = 1024;

			return syscall(SYS_sched_setattr, _tid, &attributes, 0) == 0;
		}

		void pin(const pid_t _tid, const cpu_set_t& _set)
		{
			if(!g_plan.valid)
				return;
			cpu_set_t current{};
			if(sched_getaffinity(_tid, sizeof(current), &current) == 0 && CPU_EQUAL(&current, &_set))
				return;
			sched_setaffinity(_tid, sizeof(_set), &_set);
		}
	}

	void initCores()
	{
		struct Cluster
		{
			std::vector<int> cpus;
			long capacity = 0;
		};

		std::vector<Cluster> clusters;
		std::vector<long> capacities;

		for(int cpu = 0;; ++cpu)
		{
			const auto root = g_cpuRoot + std::to_string(cpu);
			const auto capacity = readLong(root + "/cpu_capacity");
			if(capacity <= 0)
				break;
			capacities.push_back(capacity);

			// a clock domain lists its cores, the first one of them adds it
			std::ifstream f(root + "/cpufreq/related_cpus");
			Cluster cluster;
			for(int c; f >> c;)
				cluster.cpus.push_back(c);
			cluster.capacity = capacity;
			std::sort(cluster.cpus.begin(), cluster.cpus.end());
			if(!cluster.cpus.empty() && cluster.cpus.front() == cpu)
				clusters.push_back(std::move(cluster));
		}

		if(capacities.empty())
			return;

		const auto fastest = *std::max_element(capacities.begin(), capacities.end());
		if(fastest == *std::min_element(capacities.begin(), capacities.end()))
			return;

		// room for two DSPs and the audio thread. The small cores are too slow for either
		const Cluster* best = nullptr;
		for(const auto& c : clusters)
		{
			if(c.cpus.size() >= 3 && c.capacity * 2 >= fastest && (!best || c.capacity > best->capacity))
				best = &c;
		}
		if(!best)
			return;

		CPU_ZERO(&g_plan.dsp);
		CPU_ZERO(&g_plan.audio);
		CPU_ZERO(&g_plan.others);

		const auto firstDsp = best->cpus.size() - 2;
		for(size_t i=0; i<best->cpus.size(); ++i)
			CPU_SET(best->cpus[i], i >= firstDsp ? &g_plan.dsp : &g_plan.audio);

		for(size_t c=0; c<capacities.size(); ++c)
		{
			if(capacities[c] * 2 >= fastest && !CPU_ISSET(c, &g_plan.dsp))
				CPU_SET(c, &g_plan.others);
		}

		g_plan.floorCpu = best->cpus[firstDsp];
		g_plan.valid = true;

		pin(0, g_plan.others);

		fprintf(stderr, "Cores: DSPs on %d and %d, user interface and everything else on %d other fast ones\n",
				best->cpus[firstDsp], best->cpus[firstDsp + 1], CPU_COUNT(&g_plan.others));
	}

	void setupAudioThread(std::string& _how)
	{
		pin(0, g_plan.audio);
		makeRealtime(currentThread(), _how);
	}

	void maintainThreads(const bool _realtime)
	{
		// only the manager thread gets here
		static std::array<int, 8> waited{};
		static bool restored = false;

		if(restored)
		{
			limitRealtime(g_rtTimeSoft);
			restored = false;
		}

		for(size_t i=0; i<g_demoted.size(); ++i)
		{
			const auto tid = g_demoted[i].load();
			if(!tid || ++waited[i] < 4)
				continue;
			waited[i] = 0;
			g_demoted[i] = 0;

			std::string how;
			if(sched_getscheduler(tid) < 0 || !makeRealtime(tid, how))
				continue;
			limitRealtime(g_rtTimeSoftAfterRestore);
			restored = true;
			fprintf(stderr, "Thread %d was busy for 100 ms without a pause, now %s again\n", static_cast<int>(tid),
					how.c_str());
		}

		auto* dir = opendir("/proc/self/task");
		if(!dir)
			return;

		while(const auto* entry = readdir(dir))
		{
			const auto tid = static_cast<pid_t>(atoi(entry->d_name));
			if(tid <= 0)
				continue;

			std::string name;
			std::ifstream f(std::string("/proc/self/task/") + entry->d_name + "/comm");
			std::getline(f, name);
			if(name.compare(0, 4, "DSP ") != 0)		// see dsp56k::DSPThread::threadFunc
				continue;

			pin(tid, g_plan.dsp);

			static std::set<pid_t> fullClock;
			if(g_plan.valid && fullClock.insert(tid).second && !requestFullClock(tid))
				fprintf(stderr, "Thread \"%s\": unable to request the full clock: %s\n", name.c_str(), strerror(errno));

			if(!_realtime || isRealtime(tid) || isDemoted(tid))
				continue;

			// not again and again if it is not permitted
			static std::set<pid_t> refused;
			if(refused.count(tid))
				continue;

			std::string how;
			if(!makeRealtime(tid, how))
				refused.insert(tid);
			fprintf(stderr, "Thread \"%s\": %s\n", name.c_str(), how.c_str());
		}
		closedir(dir);
	}

	ClockFloor::ClockFloor()
	{
		if(!g_plan.valid)
			return;

		const auto dir = g_cpuRoot + std::to_string(g_plan.floorCpu) + "/cpufreq/";
		const auto path = dir + "scaling_min_freq";
		const auto maximum = readLong(dir + "cpuinfo_max_freq");
		const auto previous = readLong(path);

		auto share = g_clockShare;
		if(const auto* e = getenv("TUS_CLOCK_SHARE"))	// for measurements
			share = atof(e);
		const auto wanted = static_cast<long>(share * static_cast<double>(maximum));

		if(maximum <= 0 || previous <= 0 || previous >= wanted || access(path.c_str(), W_OK) != 0)
			return;

		{
			std::ofstream note(clockNote());
			note << path << ' ' << previous << '\n';
		}

		if(!writeLong(path, wanted))
			return;

		m_path = path;
		m_previous = previous;
	}

	ClockFloor::~ClockFloor()
	{
		if(m_path.empty())
			return;
		writeLong(m_path, m_previous);
		unlink(clockNote().c_str());
	}

	void ClockFloor::restoreStale()
	{
		{
			std::ifstream f(clockNote());
			std::string path;
			long previous = 0;
			if(!(f >> path >> previous) || previous <= 0)
				return;
			writeLong(path, previous);
		}
		unlink(clockNote().c_str());
	}

	StayAwake::StayAwake(const std::string& _appName)
	{
		sd_bus* bus = nullptr;
		sd_bus_message* reply = nullptr;
		sd_bus_error error = SD_BUS_ERROR_NULL;
		int fd = -1;

		if (sd_bus_open_system(&bus) >= 0 &&
			sd_bus_call_method(bus, "org.freedesktop.login1", "/org/freedesktop/login1",
							   "org.freedesktop.login1.Manager", "Inhibit", &error, &reply, "ssss", "idle:sleep",
							   _appName.c_str(), "Playing live", "block") >= 0 &&
			sd_bus_message_read(reply, "h", &fd) >= 0)
		{
			// the message owns its copy
			m_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
		}

		if(m_fd < 0)
			fprintf(stderr, "Unable to keep the system awake: %s\n", error.message ? error.message : "no logind");

		sd_bus_message_unref(reply);
		sd_bus_error_free(&error);
		sd_bus_flush_close_unref(bus);
	}

	StayAwake::~StayAwake()
	{
		if(m_fd >= 0)
			close(m_fd);
	}
}
