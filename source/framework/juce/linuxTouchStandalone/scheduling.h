#pragma once

#include <string>
#include <sys/types.h>

// Where the threads of a standalone run on a phone, and how fast. Taken over from the Linux app of KernAmp
// (vst/KernAmp/linux/AudioIo.*, GPLv3, same author), with another placement: there one thread renders, here two DSP
// threads and the audio thread work on the same block.
namespace linuxTouch
{
	// Decides which cores do what, from the capacities and clock domains the kernel reports. Has to be called before
	// any thread is started, they inherit where they may run. A machine with equal cores is left alone.
	//
	// Two DSPs that exchange data for every sample have to stay in one cluster. Measured on a Snapdragon 8 Gen 2 with
	// the demo song of the Virus TI2, both DSPs unthrottled: 2.35x to 2.53x real time on two of the four middle
	// cores, 1.37x to 1.46x with one of them on the fastest core, which is in a cluster of its own.
	void initCores();

	// The audio thread calls this for itself. _how gets a text for the log
	void setupAudioThread(std::string& _how);

	// To be called four times a second: the DSP threads belong to the emulator, which starts them when it creates a
	// device. Finds them by name and moves them to their cores, as real-time threads if _realtime. Also makes a thread
	// real-time again that had to give it up, see onCpuLimit()
	void maintainThreads(bool _realtime);

	// Keeps the clock of the cores that render from going down while something plays. The governor sees cores that are
	// idle most of the time and clocks them down until single blocks take too long. Needs write access to
	// scaling_min_freq, see tus-standalone-tmpfiles.conf, and does nothing without it
	class ClockFloor
	{
	public:
		ClockFloor();
		~ClockFloor();

		ClockFloor(const ClockFloor&) = delete;
		ClockFloor& operator = (const ClockFloor&) = delete;

		bool isActive() const { return !m_path.empty(); }

		// puts the old value back if the program crashed the last time
		static void restoreStale();

	private:
		std::string m_path;
		long m_previous = 0;
	};

	// keeps the system from going to sleep, a phone does after a few minutes without a touch
	class StayAwake
	{
	public:
		explicit StayAwake(const std::string& _appName);
		~StayAwake();

		StayAwake(const StayAwake&) = delete;
		StayAwake& operator = (const StayAwake&) = delete;

	private:
		int m_fd = -1;
	};
}
