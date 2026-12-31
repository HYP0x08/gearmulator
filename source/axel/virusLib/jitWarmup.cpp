#include "jitWarmup.h"

#include "dspSingle.h"

#include "baseLib/filesystem.h"

#include "dsp56kBase/logging.h"

#include "dsp56kEmu/dsp.h"
#include "dsp56kEmu/jit.h"
#include "dsp56kEmu/jitdspmode.h"

#include <chrono>
#include <cstdio>
#include <cstring>

namespace dsp56k
{
	// what the JIT calls for an address without code and for one in the middle of a block, see jitblockchain.cpp
	void funcCreate(JitDspPtr* _jit, TWord _pc) noexcept;
	void funcRecreate(JitDspPtr* _jit, TWord _pc) noexcept;
}

namespace virusLib
{
	namespace
	{
		constexpr uint32_t g_fileVersion = 0x324a5756;		// "VWJ2"

		// Far more than a firmware has, a damaged file must not grow without end
		constexpr size_t g_maxEntries = 0x20000;

		// Words from the start of a block that have to be the same as when it was remembered. An address that is not
		// the start of an instruction in the code of today would be compiled as nonsense
		constexpr uint32_t g_hashWords = 8;

		constexpr size_t g_maxRounds = 4;

		// A phone may kill a program instead of closing it
		constexpr auto g_saveInterval = std::chrono::seconds(20);

		// A value of an M register that gives this addressing mode
		uint32_t toModifier(const dsp56k::AddressingMode _mode)
		{
			for (const uint32_t m : {0xffffffu, 0x000000u, 0x000001u, 0x008000u})
			{
				if(dsp56k::JitDspMode::calcAddressingMode(dsp56k::TReg24(m)) == _mode)
					return m;
			}
			return 0xffffff;
		}

		uint32_t getMode(const dsp56k::DSP& _dsp)
		{
			dsp56k::JitDspMode mode;
			mode.initialize(_dsp);
			return mode.get();
		}
	}

	JitWarmup::JitWarmup(DspSingle& _dsp, std::string _filename) : m_dsp(_dsp), m_filename(std::move(_filename))
	{
		load();

		// the JIT asks for the configuration of every block it is about to compile
		auto& jit = m_dsp.getJIT();
		auto config = jit.getConfig();
		config.getBlockConfig = [this](const dsp56k::TWord _pc) -> std::optional<dsp56k::JitConfig>
		{
			onCompile(_pc);
			return {};
		};
		jit.setConfig(config);

		m_thread = std::thread([this] { threadFunc(); });
	}

	JitWarmup::~JitWarmup()
	{
		{
			const std::lock_guard lock(m_mutex);
			m_exit = true;
		}
		m_cv.notify_one();
		m_thread.join();
		save();
	}

	void JitWarmup::onCompile(const uint32_t _pc)
	{
		const auto& dsp = m_dsp.getDSP();

		// The firmware patches these all the time. What is in the vector table depends on more than the mode
		if(m_dsp.getJIT().isVolatileP(_pc) || dsp.isVectorAddress(_pc))
			return;

		const Entry entry{getMode(dsp), _pc, calcHash(_pc)};

		const std::lock_guard lock(m_mutex);
		m_changed |= add(entry);
	}

	bool JitWarmup::add(const Entry& _entry)
	{
		const auto key = static_cast<uint64_t>(_entry.mode) << 32 | _entry.pc;

		const auto it = m_index.find(key);
		if(it != m_index.end())
		{
			auto& hash = m_entries[it->second].hash;
			if(hash == _entry.hash)
				return false;
			hash = _entry.hash;
			return true;
		}

		if(m_entries.size() >= g_maxEntries)
			return false;

		m_index.insert({key, m_entries.size()});
		m_entries.push_back(_entry);
		return true;
	}

	uint32_t JitWarmup::calcHash(const uint32_t _pc) const
	{
		const auto& mem = m_dsp.getMemory();

		uint32_t hash = 0x811c9dc5;		// FNV-1a
		for(uint32_t i=0; i<g_hashWords && _pc + i < mem.sizeP(); ++i)
			hash = (hash ^ mem.get(dsp56k::MemArea_P, _pc + i)) * 0x01000193;
		return hash;
	}

	void JitWarmup::compile()
	{
		std::vector<Entry> entries;

		{
			const std::lock_guard lock(m_mutex);
			for (const auto& entry : m_entries)
			{
				if(entry.hash == calcHash(entry.pc))
					entries.push_back(entry);
			}
		}

		auto& regs = m_dsp.getDSP().regs();
		const auto sr = regs.sr;
		const auto m = regs.m;

		const auto begin = std::chrono::steady_clock::now();
		size_t count = 0;

		// In the order the firmware needed them: the JIT has to see the start of a loop before its body. A block ends
		// where another one begins, those that were there first are thrown away for one that begins inside of them. The
		// next round compiles them again, as the firmware does when it gets there
		for(size_t round=0; round<g_maxRounds; ++round)
		{
			const auto previous = count;
			for (const auto& entry : entries)
			{
				if(setMode(entry.mode) && compile(entry.pc))
					++count;
			}
			if(count == previous)
				break;
		}

		regs.sr = sr;
		regs.m = m;
		m_dsp.getJIT().checkModeChange();

		const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin);
		LOG("JIT warmup: " << count << " blocks for " << entries.size() << " entries compiled in " <<
			us.count() / 1000 << " ms");
	}

	bool JitWarmup::setMode(const uint32_t _mode) const
	{
		auto& dsp = m_dsp.getDSP();

		if(getMode(dsp) == _mode)
			return true;

		// The JIT keeps the code of each mode apart and compiles for the one the registers are in. No code of the DSP
		// runs before compile() puts them back
		auto& regs = dsp.regs();
		regs.sr.var = (regs.sr.var & ~dsp56k::JitDspMode::SrModeChangeRelevantBits) |
			((_mode >> 8) & dsp56k::JitDspMode::SrModeChangeRelevantBits);
		for(uint32_t i=0; i<8; ++i)
			regs.m[i] = dsp56k::TReg24(toModifier(static_cast<dsp56k::AddressingMode>((_mode >> (i * 2)) & 3)));

		m_dsp.getJIT().checkModeChange();
		return getMode(dsp) == _mode;		// else the file is damaged
	}

	bool JitWarmup::compile(const uint32_t _pc) const
	{
		auto& dsp = m_dsp.getDSP();
		auto& jit = m_dsp.getJIT();

		if(jit.isVolatileP(_pc) || dsp.isVectorAddress(_pc))
			return false;

		const auto func = dsp.getJitEntries()[_pc];

		if(func == &dsp56k::funcRecreate)
			jit.destroyToRecreate(_pc);
		else if(func != &dsp56k::funcCreate)
			return false;		// is there already

		jit.create(_pc, false);
		return true;
	}

	void JitWarmup::load()
	{
		std::vector<uint8_t> data;
		if(!baseLib::filesystem::readFile(data, m_filename) || data.size() < sizeof(g_fileVersion))
			return;

		uint32_t version;
		memcpy(&version, data.data(), sizeof(version));
		if(version != g_fileVersion)
			return;

		const auto sizeP = m_dsp.getMemory().sizeP();

		for(size_t i = sizeof(version); i + sizeof(Entry) <= data.size(); i += sizeof(Entry))
		{
			Entry entry;
			memcpy(&entry, &data[i], sizeof(entry));
			if(entry.pc < sizeP)
				add(entry);
		}
	}

	void JitWarmup::save()
	{
		std::vector<uint8_t> data;

		{
			// the DSP thread waits for this if it compiles something right now
			const std::lock_guard lock(m_mutex);
			if(!m_changed)
				return;
			m_changed = false;

			data.resize(sizeof(g_fileVersion) + m_entries.size() * sizeof(Entry));
			memcpy(data.data(), &g_fileVersion, sizeof(g_fileVersion));
			memcpy(data.data() + sizeof(g_fileVersion), m_entries.data(), m_entries.size() * sizeof(Entry));
		}

		// never leave half a file behind
		const auto temp = m_filename + ".tmp";
		if(!baseLib::filesystem::writeFile(temp, data) || std::rename(temp.c_str(), m_filename.c_str()) != 0)
			LOG("Failed to write " << m_filename);
	}

	void JitWarmup::threadFunc()
	{
		std::unique_lock lock(m_mutex);

		while(!m_cv.wait_for(lock, g_saveInterval, [this] { return m_exit; }))
		{
			lock.unlock();
			save();
			lock.lock();
		}
	}
}
