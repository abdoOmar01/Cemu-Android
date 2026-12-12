#pragma once

// Helpers for placing performance critical host threads on CPUs with cores of different speed (ARM big.LITTLE)
// and for telling the OS how busy they are (Android performance hint API)

enum class HostThreadRole
{
	EmulatedMainCore, // host thread running the emulated main PPC core
	GPU, // Latte GPU thread
	Count
};

namespace HostThreadPerformance
{
	// to be called from the thread itself
	// pins the thread to the fastest CPU cores (if pinFastCores is set and the CPU has cores of different speed)
	// and adds it to the performance hint session (if usePerformanceHint is set and the OS supports it)
	void SetupCurrentThread(HostThreadRole role, bool pinFastCores, bool usePerformanceHint);

	// to be called from the thread itself
	// on CPUs with cores of different speed, keep a background thread (e.g. shader compilation) off the fastest cores
	// so that it does not compete with the emulation threads. Does nothing if there are fewer than two other cores
	void MoveCurrentThreadOffFastCores();

	// to be called from the thread itself
	// lower the scheduling priority of a background worker thread (e.g. shader compilation) so that it only uses CPU time
	// the emulation threads leave idle. Currently only done on Android
	void LowerCurrentThreadPriority();

	// report how busy the most loaded critical thread was since the last report (0.0 - 1.0)
	// the OS raises CPU clocks when the load is above the target and may lower them when it is below
	void ReportLoad(float busyFraction);
}
