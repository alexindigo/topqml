#include "NvmlProcessApi.h"

#include <algorithm>
#include <utility>

namespace GpuProcs::NvmlProcessApi {
namespace {

template<typename Record, typename Query>
ReadResult<Record> readRecords(Query query)
{
    unsigned int count = 0;
    Return error = query(nullptr, &count);
    if (error != Success && error != InsufficientSize)
        return {ReadStatus::ApiError, error, {}};
    if (count == 0) {
        if (error == Success)
            return {ReadStatus::Success, Success, {}};
        return {ReadStatus::InvalidCount, error, {}};
    }

    std::vector<Record> records;
    for (;;) {
        records.resize(count);
        const unsigned int capacity = count;
        error = query(records.data(), &count);
        if (error == InsufficientSize) {
            // A resize request must actually supply a larger required count.
            if (count <= capacity)
                return {ReadStatus::InvalidCount, error, {}};
            continue;
        }
        if (error != Success)
            return {ReadStatus::ApiError, error, {}};
        if (count > capacity)
            return {ReadStatus::InvalidCount, error, {}};
        records.resize(count);
        return {ReadStatus::Success, Success, std::move(records)};
    }
}

} // namespace

ReadResult<UtilizationSample> readUtilization(GetUtilization function, Device device,
                                             unsigned long long lastSeenTimestamp)
{
    if (!function) return {};
    return readRecords<UtilizationSample>([=](UtilizationSample* records, unsigned int* count) {
        return function(device, records, count, lastSeenTimestamp);
    });
}

ReadResult<ProcessInfo> readCompute(GetComputeProcesses function, Device device)
{
    if (!function) return {};
    return readRecords<ProcessInfo>([=](ProcessInfo* records, unsigned int* count) {
        return function(device, count, records);
    });
}

void mergeDeviceSamples(QHash<quint64, ProcGpu>& out,
                        const ReadResult<UtilizationSample>& utilization,
                        const ReadResult<ProcessInfo>& compute,
                        unsigned long long& lastSeenTimestamp)
{
    if (utilization.success()) {
        QHash<unsigned int, UtilizationSample> latest;
        for (const auto& sample : utilization.records) {
            lastSeenTimestamp = std::max(lastSeenTimestamp, sample.timeStamp);
            const auto previous = latest.constFind(sample.pid);
            if (previous == latest.cend() || sample.timeStamp > previous->timeStamp)
                latest.insert(sample.pid, sample);
        }
        for (const auto& sample : latest) {
            auto& process = out[sample.pid];
            const double busy = sample.smUtil;
            // Keep the timestamp of the sample supplying the maximum, including
            // the newest timestamp when device utilization values tie.
            if (busy > process.busyPct ||
                (busy == process.busyPct && sample.timeStamp > process.nvmlTimestamp)) {
                process.busyPct = busy;
                process.nvmlTimestamp = sample.timeStamp;
            }
            process.valid = true;
        }
    }
    if (compute.success()) {
        for (const auto& info : compute.records) {
            if (info.usedGpuMemory == ValueNotAvailable) continue;
            auto& process = out[info.pid];
            process.memBytes += info.usedGpuMemory;
            process.valid = true;
        }
    }
}

void mergeIdentitySamples(QHash<quint64, ProcGpu>& out,
                          const Identities& before, const Identities& after,
                          const ReadResult<UtilizationSample>& utilization,
                          const ReadResult<ProcessInfo>& compute, DeviceState& state)
{
    Identities stable;
    for (auto it = before.cbegin(); it != before.cend(); ++it) {
        const auto current = after.constFind(it.key());
        if (current != after.cend() && current.value() == it.value())
            stable.insert(it.key(), it.value());
    }
    for (auto it = state.processes.begin(); it != state.processes.end();) {
        const auto current = stable.constFind(it.key());
        if (current == stable.cend() || current.value() != it->startTicks)
            it = state.processes.erase(it);
        else
            ++it;
    }
    for (auto it = out.begin(); it != out.end();) {
        const auto current = stable.constFind(it.key());
        if (current == stable.cend() || current.value() != it->startTicks)
            it = out.erase(it);
        else
            ++it;
    }

    ReadResult<UtilizationSample> acceptedUtil{utilization.status, utilization.error, {}};
    ReadResult<ProcessInfo> acceptedCompute{compute.status, compute.error, {}};
    if (utilization.success()) {
        QHash<unsigned int, UtilizationSample> latest;
        for (const auto& sample : utilization.records) {
            state.lastSeenTimestamp = std::max(state.lastSeenTimestamp, sample.timeStamp);
            const auto previous = latest.constFind(sample.pid);
            if (previous == latest.cend() || sample.timeStamp > previous->timeStamp)
                latest.insert(sample.pid, sample);
        }
        for (const auto& sample : latest) {
            const auto identity = stable.constFind(sample.pid);
            if (identity == stable.cend()) continue;
            auto& process = state.processes[sample.pid];
            process.startTicks = identity.value();
            if (process.baseline && sample.timeStamp > *process.baseline)
                acceptedUtil.records.push_back(sample);
            if (!process.baseline || sample.timeStamp > *process.baseline)
                process.baseline = sample.timeStamp;
        }
    }
    if (compute.success()) {
        for (const auto& info : compute.records) {
            if (stable.contains(info.pid)) acceptedCompute.records.push_back(info);
        }
    }
    mergeDeviceSamples(out, acceptedUtil, acceptedCompute, state.lastSeenTimestamp);
    for (auto it = out.begin(); it != out.end(); ++it)
        it->startTicks = stable.value(it.key());
}

} // namespace GpuProcs::NvmlProcessApi
