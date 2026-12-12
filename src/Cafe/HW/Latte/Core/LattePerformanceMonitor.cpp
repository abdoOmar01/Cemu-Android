#include "Cafe/HW/Latte/Core/LattePerformanceMonitor.h"
#include "Cafe/HW/Latte/Core/LatteOverlay.h"
#include "Cafe/CafeSystem.h"
#include "util/helpers/HostThreadPerformance.h"

performanceMonitor_t performanceMonitor{};

static float LattePerformanceMonitor_ratioToPercent(uint64 part, uint64 total)
{
	if (total == 0)
		return 0.0f;
	return std::clamp((float)((double)part * 100.0 / (double)total), 0.0f, 100.0f);
}

static void LattePerformanceMonitor_sampleLoad(double fps)
{
	auto& load = performanceMonitor.load;
	uint64 nowTick = LattePerfStatAccumulator::now();
	uint64 mainCoreIdle = load.mainCoreIdle.get();
	uint64 gpuThreadIdle = load.gpuThreadIdle.get();
	uint64 gpuThreadWait = load.gpuThreadWaitHostGPU.get();
	if (load.lastSampleTick != 0)
	{
		uint64 elapsed = nowTick - load.lastSampleTick;
		performanceMonitor.stats.mainCoreBusy = 100.0f - LattePerformanceMonitor_ratioToPercent(mainCoreIdle - load.lastMainCoreIdle, elapsed);
		float gpuIdle = LattePerformanceMonitor_ratioToPercent(gpuThreadIdle - load.lastGpuThreadIdle, elapsed);
		float gpuWait = LattePerformanceMonitor_ratioToPercent(gpuThreadWait - load.lastGpuThreadWaitHostGPU, elapsed);
		performanceMonitor.stats.gpuThreadWaitHostGPU = gpuWait;
		performanceMonitor.stats.gpuThreadBusy = std::max(0.0f, 100.0f - gpuIdle - gpuWait);
		for (size_t i = 0; i < (size_t)LatteGPUWaitReason::Count; i++)
		{
			uint64 value = load.gpuWaitByReason[i].get();
			performanceMonitor.stats.gpuWaitByReason[i] = LattePerformanceMonitor_ratioToPercent(value - load.lastGpuWaitByReason[i], elapsed);
			load.lastGpuWaitByReason[i] = value;
		}
		// write the breakdown to the log every 15 seconds so that bottlenecks can be diagnosed from a log file
		uint32 tickCount = GetTickCount();
		if (fps > 0.0 && (tickCount - load.lastLogTime) >= 15000)
		{
			load.lastLogTime = tickCount;
			const auto& waits = performanceMonitor.stats.gpuWaitByReason;
			cemuLog_log(LogType::Force, "Perf: {:.1f} FPS | emulated main CPU busy {:.0f}% | GPU thread busy {:.0f}%, waiting for host GPU {:.0f}% (previous frame {:.0f}%, queries {:.0f}%, readback {:.0f}%, buffers full {:.0f}%, acquire {:.0f}%, present {:.0f}%, other {:.0f}%) | per frame: {} render passes, {} submits, {} self-dependency breaks, {} barriers, {} clears ({} done in render pass)",
				fps, performanceMonitor.stats.mainCoreBusy, performanceMonitor.stats.gpuThreadBusy, performanceMonitor.stats.gpuThreadWaitHostGPU,
				waits[(size_t)LatteGPUWaitReason::PreviousFrame], waits[(size_t)LatteGPUWaitReason::OcclusionQuery], waits[(size_t)LatteGPUWaitReason::TextureReadback],
				waits[(size_t)LatteGPUWaitReason::BufferFull], waits[(size_t)LatteGPUWaitReason::Acquire], waits[(size_t)LatteGPUWaitReason::Present], waits[(size_t)LatteGPUWaitReason::Other],
				performanceMonitor.stats.renderPassesPerFrame, performanceMonitor.stats.submitsPerFrame, performanceMonitor.stats.selfDependencyBreaksPerFrame, performanceMonitor.stats.barriersPerFrame,
				performanceMonitor.stats.clearsPerFrame, performanceMonitor.stats.clearsInRenderPassPerFrame);
		}
	}
	load.lastSampleTick = nowTick;
	load.lastMainCoreIdle = mainCoreIdle;
	load.lastGpuThreadIdle = gpuThreadIdle;
	load.lastGpuThreadWaitHostGPU = gpuThreadWait;
}

// report the load of the busiest critical thread (emulated main CPU core or GPU thread) for this frame to the OS performance hint
static void LattePerformanceMonitor_reportFrameLoad()
{
	static uint64 s_lastTick = 0;
	static uint64 s_lastMainCoreIdle = 0;
	static uint64 s_lastGpuThreadNotBusy = 0;
	auto& load = performanceMonitor.load;
	uint64 nowTick = LattePerfStatAccumulator::now();
	uint64 mainCoreIdle = load.mainCoreIdle.get();
	uint64 gpuThreadNotBusy = load.gpuThreadIdle.get() + load.gpuThreadWaitHostGPU.get();
	if (s_lastTick != 0 && nowTick > s_lastTick)
	{
		double elapsed = (double)(nowTick - s_lastTick);
		double mainCoreBusy = 1.0 - (double)(mainCoreIdle - s_lastMainCoreIdle) / elapsed;
		double gpuThreadBusy = 1.0 - (double)(gpuThreadNotBusy - s_lastGpuThreadNotBusy) / elapsed;
		HostThreadPerformance::ReportLoad((float)std::max(mainCoreBusy, gpuThreadBusy));
	}
	s_lastTick = nowTick;
	s_lastMainCoreIdle = mainCoreIdle;
	s_lastGpuThreadNotBusy = gpuThreadNotBusy;
}

void LattePerformanceMonitor_frameEnd()
{
	LattePerformanceMonitor_reportFrameLoad();
	// per-frame stats
	performanceMonitor.gpuTime_shaderCreate.frameFinished();
	performanceMonitor.gpuTime_frameTime.frameFinished();
	performanceMonitor.gpuTime_idleTime.frameFinished();
	performanceMonitor.gpuTime_fenceTime.frameFinished();

	performanceMonitor.gpuTime_dcStageTextures.frameFinished();
	performanceMonitor.gpuTime_dcStageVertexMgr.frameFinished();
	performanceMonitor.gpuTime_dcStageShaderAndUniformMgr.frameFinished();
	performanceMonitor.gpuTime_dcStageIndexMgr.frameFinished();
	performanceMonitor.gpuTime_dcStageMRT.frameFinished();
	performanceMonitor.gpuTime_dcStageDrawcallAPI.frameFinished();
	performanceMonitor.gpuTime_waitForAsync.frameFinished();

	uint32 elapsedTime = GetTickCount() - performanceMonitor.cycle[performanceMonitor.cycleIndex].lastUpdate;
	if (elapsedTime >= 1000)
	{
		bool isFirstUpdate = performanceMonitor.cycle[performanceMonitor.cycleIndex].lastUpdate == 0;
		// sum up raw stats
		uint32 totalElapsedTime = GetTickCount() - performanceMonitor.cycle[(performanceMonitor.cycleIndex + 1) % PERFORMANCE_MONITOR_TRACK_CYCLES].lastUpdate;
		uint32 totalElapsedTimeFPS = GetTickCount() - performanceMonitor.cycle[(performanceMonitor.cycleIndex + PERFORMANCE_MONITOR_TRACK_CYCLES - 1) % PERFORMANCE_MONITOR_TRACK_CYCLES].lastUpdate;
		uint32 elapsedFrames = 0;
		uint32 elapsedFrames2S = 0; // elapsed frames for last two entries (seconds)
		uint64 skippedCycles = 0;
		uint64 vertexDataUploaded = 0;
		uint64 vertexDataCached = 0;
		uint64 uniformBankUploadedData = 0;
		uint64 uniformBankUploadedCount = 0;
		uint64 indexDataUploaded = 0;
		uint64 indexDataCached = 0;
		uint32 frameCounter = 0;
		uint32 drawCallCounter = 0;
		uint32 fastDrawCallCounter = 0;
		uint32 shaderBindCounter = 0;
		uint32 recompilerLeaveCount = 0;
		uint32 threadLeaveCount = 0;
		for (sint32 i = 0; i < PERFORMANCE_MONITOR_TRACK_CYCLES; i++)
		{
			elapsedFrames += performanceMonitor.cycle[i].frameCounter;
			skippedCycles += performanceMonitor.cycle[i].skippedCycles;
			vertexDataUploaded += performanceMonitor.cycle[i].vertexDataUploaded;
			vertexDataCached += performanceMonitor.cycle[i].vertexDataCached;
			uniformBankUploadedData += performanceMonitor.cycle[i].uniformBankUploadedData;
			uniformBankUploadedCount += performanceMonitor.cycle[i].uniformBankUploadedCount;
			indexDataUploaded += performanceMonitor.cycle[i].indexDataUploaded;
			indexDataCached += performanceMonitor.cycle[i].indexDataCached;
			frameCounter += performanceMonitor.cycle[i].frameCounter;
			drawCallCounter += performanceMonitor.cycle[i].drawCallCounter;
			fastDrawCallCounter += performanceMonitor.cycle[i].fastDrawCallCounter;
			shaderBindCounter += performanceMonitor.cycle[i].shaderBindCount;
			recompilerLeaveCount += performanceMonitor.cycle[i].recompilerLeaveCount;
			threadLeaveCount += performanceMonitor.cycle[i].threadLeaveCount;
		}
		elapsedFrames = std::max<uint32>(elapsedFrames, 1);
		elapsedFrames2S = performanceMonitor.cycle[(performanceMonitor.cycleIndex + PERFORMANCE_MONITOR_TRACK_CYCLES - 0) % PERFORMANCE_MONITOR_TRACK_CYCLES].frameCounter;
		elapsedFrames2S += performanceMonitor.cycle[(performanceMonitor.cycleIndex + PERFORMANCE_MONITOR_TRACK_CYCLES - 1) % PERFORMANCE_MONITOR_TRACK_CYCLES].frameCounter;
		elapsedFrames2S = std::max<uint32>(elapsedFrames2S, 1);
		// calculate stats
		uint64 passedCycles = PPCInterpreter_getMainCoreCycleCounter() - performanceMonitor.cycle[(performanceMonitor.cycleIndex + 1) % PERFORMANCE_MONITOR_TRACK_CYCLES].lastCycleCount;
		passedCycles -= skippedCycles;
		uint64 vertexDataUploadPerFrame = (vertexDataUploaded / (uint64)elapsedFrames);
		vertexDataUploadPerFrame /= 1024ULL;
		uint64 vertexDataCachedPerFrame = (vertexDataCached / (uint64)elapsedFrames);
		vertexDataCachedPerFrame /= 1024ULL;
		uint64 uniformBankDataUploadedPerFrame = (uniformBankUploadedData / (uint64)elapsedFrames);
		uniformBankDataUploadedPerFrame /= 1024ULL;
		uint32 uniformBankCountUploadedPerFrame = (uint32)(uniformBankUploadedCount / (uint64)elapsedFrames);
		uint64 indexDataUploadPerFrame = (indexDataUploaded / (uint64)elapsedFrames);

		double fps = (double)elapsedFrames2S * 1000.0 / (double)totalElapsedTimeFPS;
		uint32 shaderBindsPerFrame = shaderBindCounter / elapsedFrames;
		passedCycles = passedCycles * 1000ULL / totalElapsedTime;
		uint32 rlps = (uint32)((uint64)recompilerLeaveCount * 1000ULL / (uint64)totalElapsedTime);
		uint32 tlps = (uint32)((uint64)threadLeaveCount * 1000ULL / (uint64)totalElapsedTime);
		// set stats
		performanceMonitor.stats.indexDataUploadPerFrame = indexDataUploadPerFrame;
		// next counter cycle
		sint32 nextCycleIndex = (performanceMonitor.cycleIndex + 1) % PERFORMANCE_MONITOR_TRACK_CYCLES;
		performanceMonitor.cycle[nextCycleIndex].drawCallCounter = 0;
		performanceMonitor.cycle[nextCycleIndex].fastDrawCallCounter = 0;
		performanceMonitor.cycle[nextCycleIndex].frameCounter = 0;
		performanceMonitor.cycle[nextCycleIndex].shaderBindCount = 0;
		performanceMonitor.cycle[nextCycleIndex].lastCycleCount = PPCInterpreter_getMainCoreCycleCounter();
		performanceMonitor.cycle[nextCycleIndex].skippedCycles = 0;
		performanceMonitor.cycle[nextCycleIndex].vertexDataUploaded = 0;
		performanceMonitor.cycle[nextCycleIndex].vertexDataCached = 0;
		performanceMonitor.cycle[nextCycleIndex].uniformBankUploadedData = 0;
		performanceMonitor.cycle[nextCycleIndex].uniformBankUploadedCount = 0;
		performanceMonitor.cycle[nextCycleIndex].indexDataUploaded = 0;
		performanceMonitor.cycle[nextCycleIndex].indexDataCached = 0;
		performanceMonitor.cycle[nextCycleIndex].recompilerLeaveCount = 0;
		performanceMonitor.cycle[nextCycleIndex].threadLeaveCount = 0;
		performanceMonitor.cycleIndex = nextCycleIndex;

		// next update in 1 second
		performanceMonitor.cycle[performanceMonitor.cycleIndex].lastUpdate = GetTickCount();

		LattePerformanceMonitor_sampleLoad(isFirstUpdate ? 0.0 : fps);

		auto cafeSystemCallbacks = CafeSystem::getCafeSystemCallbacks();
		if (isFirstUpdate)
		{
			LatteOverlay_updateStats(0.0, 0, 0);
			if (cafeSystemCallbacks)
				cafeSystemCallbacks->updateWindowTitles(false, false, 0.0);
		}
		else
		{
			LatteOverlay_updateStats(fps, drawCallCounter / elapsedFrames, fastDrawCallCounter / elapsedFrames);
			if (cafeSystemCallbacks)
				cafeSystemCallbacks->updateWindowTitles(false, false, fps);
		}
	}
}

void LattePerformanceMonitor_frameBegin()
{
	// keep the counts of the finished frame for the log
	performanceMonitor.stats.renderPassesPerFrame = performanceMonitor.vk.numBeginRenderpassPerFrame.get();
	performanceMonitor.stats.submitsPerFrame = performanceMonitor.vk.numSubmitsPerFrame.get();
	performanceMonitor.stats.selfDependencyBreaksPerFrame = performanceMonitor.vk.numSelfDependencyPassBreaksPerFrame.get();
	performanceMonitor.stats.barriersPerFrame = performanceMonitor.vk.numDrawBarriersPerFrame.get();
	performanceMonitor.stats.clearsPerFrame = performanceMonitor.vk.numClearsPerFrame.get();
	performanceMonitor.stats.clearsInRenderPassPerFrame = performanceMonitor.vk.numClearsInRenderPassPerFrame.get();
	performanceMonitor.vk.numClearsPerFrame.reset();
	performanceMonitor.vk.numClearsInRenderPassPerFrame.reset();
	performanceMonitor.vk.numSubmitsPerFrame.reset();
	performanceMonitor.vk.numSelfDependencyPassBreaksPerFrame.reset();
	performanceMonitor.vk.numDrawBarriersPerFrame.reset();
	performanceMonitor.vk.numBeginRenderpassPerFrame.reset();
	performanceMonitor.vk.numDirectBufferUploads.reset();
}
