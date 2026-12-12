#include "util/helpers/HostThreadPerformance.h"

#if BOOST_OS_LINUX
#include <sched.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#endif

#if __ANDROID__
#include <dlfcn.h>
#endif

namespace HostThreadPerformance
{
#if BOOST_OS_LINUX
	struct FastCoreSet
	{
		bool initialized{false};
		bool valid{false};
		cpu_set_t cpuSet;
		std::vector<uint32> cores;
	};

	static std::optional<uint64> ReadSysfsValue(const std::string& path)
	{
		std::ifstream file(path);
		if (!file)
			return std::nullopt;
		uint64 value = 0;
		if (!(file >> value))
			return std::nullopt;
		return value;
	}

	// find the fastest cores by reading the per core capacity (or maximum frequency as fallback) from sysfs
	static const FastCoreSet& GetFastCoreSet()
	{
		static FastCoreSet s_fastCores;
		static std::mutex s_mutex;
		std::unique_lock _l(s_mutex);
		if (s_fastCores.initialized)
			return s_fastCores;
		s_fastCores.initialized = true;

		long numCores = sysconf(_SC_NPROCESSORS_CONF);
		if (numCores <= 1 || numCores > CPU_SETSIZE)
			return s_fastCores;
		std::vector<uint64> coreSpeed(numCores, 0);
		for (const char* source : {"cpu_capacity", "cpufreq/cpuinfo_max_freq"})
		{
			bool allRead = true;
			for (long i = 0; i < numCores; i++)
			{
				auto value = ReadSysfsValue(fmt::format("/sys/devices/system/cpu/cpu{}/{}", i, source));
				if (!value || *value == 0)
				{
					allRead = false;
					break;
				}
				coreSpeed[i] = *value;
			}
			if (allRead)
				break;
			std::fill(coreSpeed.begin(), coreSpeed.end(), 0);
		}
		if (coreSpeed[0] == 0)
		{
			cemuLog_log(LogType::Force, "CPU: could not read core capacities, threads are not pinned");
			return s_fastCores;
		}
		// take tiers of cores from the fastest down until there are at least two cores
		// (e.g. one prime core + the big cores) so that the main CPU thread and the GPU thread do not compete for a single core
		std::vector<uint64> tiers = coreSpeed;
		std::sort(tiers.begin(), tiers.end(), std::greater<>());
		tiers.erase(std::unique(tiers.begin(), tiers.end()), tiers.end());
		std::string coreSpeedStr;
		for (long i = 0; i < numCores; i++)
			coreSpeedStr.append(fmt::format("{}{}", i == 0 ? "" : " ", coreSpeed[i]));
		if (tiers.size() <= 1)
		{
			cemuLog_log(LogType::Force, "CPU: all {} cores have the same speed ({}), threads are not pinned", numCores, coreSpeedStr);
			return s_fastCores;
		}
		uint64 threshold = tiers[0];
		for (uint64 tier : tiers)
		{
			threshold = tier;
			size_t count = std::count_if(coreSpeed.begin(), coreSpeed.end(), [&](uint64 v) { return v >= threshold; });
			if (count >= 2)
				break;
		}
		CPU_ZERO(&s_fastCores.cpuSet);
		for (long i = 0; i < numCores; i++)
		{
			if (coreSpeed[i] >= threshold)
			{
				CPU_SET(i, &s_fastCores.cpuSet);
				s_fastCores.cores.emplace_back(i);
			}
		}
		if (s_fastCores.cores.size() >= (size_t)numCores)
			return s_fastCores;
		s_fastCores.valid = true;
		cemuLog_log(LogType::Force, "CPU: core speeds {}, fast cores: {}", coreSpeedStr, fmt::join(s_fastCores.cores, ","));
		return s_fastCores;
	}

	static void PinCurrentThreadToOtherCores()
	{
		const FastCoreSet& fastCores = GetFastCoreSet();
		if (!fastCores.valid)
			return;
		long numCores = sysconf(_SC_NPROCESSORS_CONF);
		cpu_set_t otherCores;
		CPU_ZERO(&otherCores);
		sint32 count = 0;
		for (long i = 0; i < numCores && i < CPU_SETSIZE; i++)
		{
			if (!CPU_ISSET(i, &fastCores.cpuSet))
			{
				CPU_SET(i, &otherCores);
				count++;
			}
		}
		if (count < 2)
			return;
		sched_setaffinity(0, sizeof(cpu_set_t), &otherCores);
	}

	static void PinCurrentThreadToFastCores(HostThreadRole role)
	{
		const FastCoreSet& fastCores = GetFastCoreSet();
		if (!fastCores.valid)
			return;
		const char* roleName = role == HostThreadRole::GPU ? "GPU thread" : "emulated main CPU core";
		if (sched_setaffinity(0, sizeof(cpu_set_t), &fastCores.cpuSet) != 0)
			cemuLog_log(LogType::Force, "CPU: failed to pin {} to the fast cores (errno {})", roleName, errno);
		else
			cemuLog_log(LogType::Force, "CPU: pinned {} to cores {}", roleName, fmt::join(fastCores.cores, ","));
	}
#endif

#if __ANDROID__
	// Android performance hint API (Android 13+), loaded dynamically since the app supports older versions
	struct APerformanceHintManager;
	struct APerformanceHintSession;

	class PerformanceHint
	{
	public:
		static PerformanceHint& Get()
		{
			static PerformanceHint s_instance;
			return s_instance;
		}

		void RegisterThread(HostThreadRole role, int32_t tid)
		{
			std::unique_lock _l(m_mutex);
			if (!LoadAPI())
				return;
			m_threadIds[(size_t)role] = tid;
			m_sessionOutdated = true;
		}

		void ReportLoad(float busyFraction)
		{
			std::unique_lock _l(m_mutex);
			if (!m_apiLoaded)
				return;
			if (m_sessionOutdated)
				RecreateSession();
			if (!m_session)
				return;
			busyFraction = std::clamp(busyFraction, 0.0f, 1.0f);
			int64_t actualDuration = (int64_t)(busyFraction * (float)kReferenceDurationNs);
			if (actualDuration <= 0)
				actualDuration = 1;
			m_reportActualWorkDuration(m_session, actualDuration);
		}

	private:
		// load is reported as a fraction of this reference duration. The target is 85% load, above it the OS should raise the clocks
		static constexpr int64_t kReferenceDurationNs = 16'666'667;
		static constexpr int64_t kTargetDurationNs = kReferenceDurationNs * 85 / 100;

		bool LoadAPI()
		{
			if (m_apiLoaded)
				return true;
			if (m_apiLoadAttempted)
				return false;
			m_apiLoadAttempted = true;
			void* lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
			if (!lib)
				return false;
			m_getManager = (decltype(m_getManager))dlsym(lib, "APerformanceHint_getManager");
			m_createSession = (decltype(m_createSession))dlsym(lib, "APerformanceHint_createSession");
			m_reportActualWorkDuration = (decltype(m_reportActualWorkDuration))dlsym(lib, "APerformanceHint_reportActualWorkDuration");
			m_closeSession = (decltype(m_closeSession))dlsym(lib, "APerformanceHint_closeSession");
			if (!m_getManager || !m_createSession || !m_reportActualWorkDuration || !m_closeSession)
			{
				cemuLog_log(LogType::Force, "CPU: performance hint API not available (requires Android 13)");
				return false;
			}
			m_manager = m_getManager();
			if (!m_manager)
			{
				cemuLog_log(LogType::Force, "CPU: performance hint manager not available");
				return false;
			}
			m_apiLoaded = true;
			return true;
		}

		void RecreateSession()
		{
			m_sessionOutdated = false;
			if (m_session)
			{
				m_closeSession(m_session);
				m_session = nullptr;
			}
			std::vector<int32_t> threadIds;
			for (int32_t tid : m_threadIds)
				if (tid != 0)
					threadIds.emplace_back(tid);
			if (threadIds.empty())
				return;
			m_session = m_createSession(m_manager, threadIds.data(), threadIds.size(), kTargetDurationNs);
			if (m_session)
				cemuLog_log(LogType::Force, "CPU: performance hint session created for {} threads", threadIds.size());
			else
				cemuLog_log(LogType::Force, "CPU: failed to create performance hint session");
		}

		std::mutex m_mutex;
		bool m_apiLoadAttempted{false};
		bool m_apiLoaded{false};
		bool m_sessionOutdated{false};
		std::array<int32_t, (size_t)HostThreadRole::Count> m_threadIds{};
		APerformanceHintManager* m_manager{nullptr};
		APerformanceHintSession* m_session{nullptr};
		APerformanceHintManager* (*m_getManager)(){nullptr};
		APerformanceHintSession* (*m_createSession)(APerformanceHintManager*, const int32_t*, size_t, int64_t){nullptr};
		int (*m_reportActualWorkDuration)(APerformanceHintSession*, int64_t){nullptr};
		void (*m_closeSession)(APerformanceHintSession*){nullptr};
	};
#endif

	void SetupCurrentThread(HostThreadRole role, bool pinFastCores, bool usePerformanceHint)
	{
#if BOOST_OS_LINUX
		if (pinFastCores)
			PinCurrentThreadToFastCores(role);
#endif
#if __ANDROID__
		if (usePerformanceHint)
			PerformanceHint::Get().RegisterThread(role, (int32_t)syscall(SYS_gettid));
#endif
	}

	void MoveCurrentThreadOffFastCores()
	{
#if BOOST_OS_LINUX
		PinCurrentThreadToOtherCores();
#endif
	}

	void LowerCurrentThreadPriority()
	{
#if __ANDROID__
		// on Linux setpriority() with a thread id only affects that thread
		// nice 10 corresponds to Android's THREAD_PRIORITY_BACKGROUND
		setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
	}

	void ReportLoad(float busyFraction)
	{
#if __ANDROID__
		PerformanceHint::Get().ReportLoad(busyFraction);
#endif
	}
}
