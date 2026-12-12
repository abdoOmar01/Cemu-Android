#pragma once

#define PERFORMANCE_MONITOR_TRACK_CYCLES	(5) // one cycle lasts one second

// todo - replace PPCTimer with HighResolutionTimer.h
uint64 PPCTimer_getRawTsc();
uint64 PPCTimer_tscToMicroseconds(uint64 us);

class LattePerfStatTimer
{
public:
	void beginMeasuring()
	{
		timerStart = PPCTimer_getRawTsc();
	}

	void endMeasuring()
	{
		uint64 dif = PPCTimer_getRawTsc() - timerStart;
		currentSum += dif;
	}

	void frameFinished()
	{
		previousFrame = currentSum;
		currentSum = 0;
	}

	uint64 getPreviousFrameValue()
	{
		return previousFrame;
	}

private:
	uint64 currentSum{};
	uint64 previousFrame{};
	uint64 timerStart{};
};

// accumulates host time across frames and threads. Sampled about once per second to calculate load percentages
class LattePerfStatAccumulator
{
public:
	static uint64 now()
	{
		return PPCTimer_getRawTsc();
	}

	void add(uint64 ticks)
	{
		m_total.fetch_add(ticks, std::memory_order_relaxed);
	}

	void addSince(uint64 startTick)
	{
		add(now() - startTick);
	}

	uint64 get() const
	{
		return m_total.load(std::memory_order_relaxed);
	}

private:
	std::atomic_uint64_t m_total{};
};

// measures the time from the first call to begin() until the end of the scope (nothing if begin() was never called)
class LattePerfStatScopedWait
{
public:
	explicit LattePerfStatScopedWait(LattePerfStatAccumulator& accumulator) : m_accumulator(accumulator) {}
	~LattePerfStatScopedWait()
	{
		if (m_start != 0)
			m_accumulator.addSince(m_start);
	}

	void begin()
	{
		if (m_start == 0)
			m_start = LattePerfStatAccumulator::now();
	}

private:
	LattePerfStatAccumulator& m_accumulator;
	uint64 m_start{0};
};

// why the GPU thread waits for the host GPU, to find the cause of GPU stalls
enum class LatteGPUWaitReason
{
	Other,
	PreviousFrame, // frame pacing: previous frame must finish before the next one is presented
	OcclusionQuery, // game waits for occlusion query results
	TextureReadback, // texture data is read back to emulated memory
	BufferFull, // ring buffers or command buffers are full
	Acquire, // waiting for the next swapchain image (compositor still uses it)
	Present, // queueing the image for presentation
	Count
};

inline thread_local LatteGPUWaitReason t_latteGPUWaitReason = LatteGPUWaitReason::Other;

class LattePerfStatWaitReasonScope
{
public:
	explicit LattePerfStatWaitReasonScope(LatteGPUWaitReason reason) : m_previous(t_latteGPUWaitReason) { t_latteGPUWaitReason = reason; }
	~LattePerfStatWaitReasonScope() { t_latteGPUWaitReason = m_previous; }
private:
	LatteGPUWaitReason m_previous;
};

class LattePerfStatCounter
{
public:
	void increment()
	{
		m_value++;
	}

	void decrement()
	{
		cemu_assert_debug(m_value > 0);
		m_value--;
	}

	void decrement(uint32 count)
	{
		cemu_assert_debug(count <= m_value);
		m_value -= count;
	}

	uint32 get()
	{
		return m_value;
	}

	void reset()
	{
		m_value = 0;
	}

private:
	std::atomic_uint32_t m_value{};
};

typedef struct
{
	struct
	{
		// CPU
		uint64 lastCycleCount;
		uint64 skippedCycles;
		uint32 recompilerLeaveCount; // increased everytime the recompiler switches back to interpreter
		uint32 threadLeaveCount; // increased everytime a thread gives up it's timeslice
		// GPU
		uint32 lastUpdate;
		uint32 frameCounter;
		uint32 drawCallCounter;
		uint32 fastDrawCallCounter;
		uint32 shaderBindCount;
		uint64 vertexDataUploaded; // amount of vertex data uploaded to GPU (bytes)
		uint64 vertexDataCached; // amount of vertex data reused from GPU cache (bytes)
		uint64 uniformBankUploadedData; // amount of uniform buffer data (excluding remapped uniforms) uploaded to GPU
		uint64 uniformBankUploadedCount; // number of separate uploads for uniformBankDataUploaded
		uint64 indexDataUploaded;
		uint64 indexDataCached;
	}cycle[PERFORMANCE_MONITOR_TRACK_CYCLES];
	sint32 cycleIndex;
	// new stats
	LattePerfStatTimer gpuTime_frameTime;
	LattePerfStatTimer gpuTime_shaderCreate;
	LattePerfStatTimer gpuTime_idleTime; // time spent waiting for new commands from CPU
	LattePerfStatTimer gpuTime_fenceTime; // time spent waiting for fence condition

	LattePerfStatTimer gpuTime_dcStageTextures; // drawcall texture/mrt setup
	LattePerfStatTimer gpuTime_dcStageVertexMgr; // drawcall vertex setup and upload
	LattePerfStatTimer gpuTime_dcStageShaderAndUniformMgr; // drawcall shader setup and uniform management/upload
	LattePerfStatTimer gpuTime_dcStageIndexMgr; // drawcall index data setup and upload
	LattePerfStatTimer gpuTime_dcStageMRT; // drawcall render target API

	LattePerfStatTimer gpuTime_dcStageDrawcallAPI; // drawcall api call
	LattePerfStatTimer gpuTime_waitForAsync; // waiting for operations to complete (e.g. GX2DrawDone or force texture readback) Also includes texture readback and occlusion query polling logic

	// generic
	uint32 numCompiledVS; // number of compiled vertex shader programs
	uint32 numCompiledGS; // number of compiled geometry shader programs
	uint32 numCompiledPS; // number of compiled pixel shader programs

	// Vulkan
	struct  
	{
		LattePerfStatCounter numDescriptorSets;
		LattePerfStatCounter numDescriptorDynUniformBuffers;
		LattePerfStatCounter numDescriptorStorageBuffers;
		LattePerfStatCounter numDescriptorSamplerTextures;
		LattePerfStatCounter numGraphicPipelines;
		LattePerfStatCounter numImages;
		LattePerfStatCounter numImageViews;
		LattePerfStatCounter numSamplers;
		LattePerfStatCounter numRenderPass;
		LattePerfStatCounter numFramebuffer;

		// per frame
		LattePerfStatCounter numDrawBarriersPerFrame;
		LattePerfStatCounter numBeginRenderpassPerFrame;
		LattePerfStatCounter numDirectBufferUploads; // buffer cache uploads written directly into unified memory
		LattePerfStatCounter numSubmitsPerFrame; // command buffer submissions
		LattePerfStatCounter numSelfDependencyPassBreaksPerFrame; // render passes restarted because a draw samples its own render target (accurate barriers)
		LattePerfStatCounter numClearsPerFrame; // render target clears requested by the game
		LattePerfStatCounter numClearsInRenderPassPerFrame; // clears that were done by the load operation of the following render pass (tile based GPUs)
	}vk;

	// load breakdown, used to tell apart CPU and GPU bottlenecks
	struct
	{
		LattePerfStatAccumulator mainCoreIdle; // emulated main CPU core had no guest thread to run
		LattePerfStatAccumulator gpuThreadIdle; // GPU thread waited for commands or data from the emulated CPU
		LattePerfStatAccumulator gpuThreadWaitHostGPU; // GPU thread waited for the host GPU (fences, swapchain, present)
		LattePerfStatAccumulator gpuWaitByReason[(size_t)LatteGPUWaitReason::Count];
		uint64 lastGpuWaitByReason[(size_t)LatteGPUWaitReason::Count];
		// last sample (updated by LattePerformanceMonitor_frameEnd)
		uint64 lastSampleTick;
		uint64 lastMainCoreIdle;
		uint64 lastGpuThreadIdle;
		uint64 lastGpuThreadWaitHostGPU;
		uint32 lastLogTime;
	}load;

	// calculated stats (per frame)
	struct
	{
		uint32 indexDataUploadPerFrame;
		// load in percent over the last sample period
		float mainCoreBusy;
		float gpuThreadBusy;
		float gpuThreadWaitHostGPU;
		float gpuWaitByReason[(size_t)LatteGPUWaitReason::Count];
		// counts of the last finished frame
		uint32 renderPassesPerFrame;
		uint32 submitsPerFrame;
		uint32 selfDependencyBreaksPerFrame;
		uint32 barriersPerFrame;
		uint32 clearsPerFrame;
		uint32 clearsInRenderPassPerFrame;
	}stats;
}performanceMonitor_t;

extern performanceMonitor_t performanceMonitor;

void LattePerformanceMonitor_frameEnd();
void LattePerformanceMonitor_frameBegin();

#define beginPerfMonProfiling(__obj) if( THasProfiling ) __obj.beginMeasuring()
#define endPerfMonProfiling(__obj) if( THasProfiling ) __obj.endMeasuring()