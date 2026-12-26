#pragma once

#include "gpu_procs.h"

#include <limits>
#include <optional>
#include <vector>

namespace GpuProcs::NvmlProcessApi {

// NVIDIA NVML 13.5.37, nvml.h (nvmlProcessUtilizationSample_t,
// nvmlProcessInfo_t/v2 record, nvmlDeviceGetComputeRunningProcesses_v3):
// https://developer.download.nvidia.com/compute/cuda/redist/cuda_nvml_dev/linux-x86_64/cuda_nvml_dev-linux-x86_64-13.5.37-archive.tar.xz
// Opaque handles match Gpu::Nvml::devices. NVML return enums use the int ABI.
using Device = void*;
using Return = int;
inline constexpr Return Success = 0;
inline constexpr Return InsufficientSize = 7;
inline constexpr unsigned long long ValueNotAvailable = std::numeric_limits<unsigned long long>::max();

struct UtilizationSample {
    unsigned int pid;
    unsigned long long timeStamp;
    unsigned int smUtil;
    unsigned int memUtil;
    unsigned int encUtil;
    unsigned int decUtil;
};

struct ProcessInfo {
    unsigned int pid;
    unsigned long long usedGpuMemory;
    unsigned int gpuInstanceId;
    unsigned int computeInstanceId;
};

using GetUtilization = Return (*)(Device, UtilizationSample*, unsigned int*, unsigned long long);
using GetComputeProcesses = Return (*)(Device, unsigned int*, ProcessInfo*);

enum class ReadStatus { Success, MissingSymbol, ApiError, InvalidCount };

template<typename Record>
struct ReadResult {
    ReadStatus status = ReadStatus::MissingSymbol;
    Return error = Success;
    std::vector<Record> records;

    bool success() const { return status == ReadStatus::Success; }
};

ReadResult<UtilizationSample> readUtilization(GetUtilization function, Device device,
                                             unsigned long long lastSeenTimestamp);
ReadResult<ProcessInfo> readCompute(GetComputeProcesses function, Device device);

// Call once per device per scan. Failed reads contribute no partial records.
// lastSeenTimestamp belongs to this device and advances only on successful reads.
void mergeDeviceSamples(QHash<quint64, ProcGpu>& out,
                        const ReadResult<UtilizationSample>& utilization,
                        const ReadResult<ProcessInfo>& compute,
                        unsigned long long& lastSeenTimestamp);

using Identities = QHash<quint64, quint64>; // live PID -> start ticks
struct IncarnationSample {
    quint64 startTicks = 0;
    std::optional<unsigned long long> baseline;
};
struct DeviceState {
    unsigned long long lastSeenTimestamp = 0;
    QHash<quint64, IncarnationSample> processes;
};

// Filter buffered PID-only records before the ABI layer's existing aggregation.
// A new incarnation warms up for one observed sample; no timestamp conversion
// between the unrelated NVML and proc clocks is assumed.
void mergeIdentitySamples(QHash<quint64, ProcGpu>& out,
                          const Identities& before, const Identities& after,
                          const ReadResult<UtilizationSample>& utilization,
                          const ReadResult<ProcessInfo>& compute, DeviceState& state);

} // namespace GpuProcs::NvmlProcessApi
