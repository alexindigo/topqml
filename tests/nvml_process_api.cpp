#include "collect/NvmlProcessApi.h"

#include <QtTest>
#include <algorithm>
#include <cstddef>
#include <type_traits>

using namespace GpuProcs::NvmlProcessApi;

namespace {
struct FakeState {
    Device device = nullptr;
    unsigned long long timestamp = 0;
    std::vector<UtilizationSample> utilization;
    std::vector<ProcessInfo> compute;
    int utilizationError = Success;
    int computeError = Success;
    unsigned int probes = 0;
    unsigned int reads = 0;
    bool grow = false;
    bool oversizedSuccess = false;
    bool invalidGrowth = false;
    bool failRead = false;
    bool probeSuccess = false;
    unsigned int probeExtra = 0;
    bool parametersCorrect = true;
} fake;

// Reference parameter order is stated independently, not through the aliases.
int fakeUtilization(void* device, UtilizationSample* samples, unsigned int* count,
                    unsigned long long timestamp)
{
    fake.parametersCorrect &= device == fake.device && timestamp == fake.timestamp && count;
    if (!count) return 2;
    if (fake.utilizationError != Success) return fake.utilizationError;
    if (!samples) {
        ++fake.probes;
        fake.parametersCorrect &= *count == 0;
        *count = fake.grow ? 1 : static_cast<unsigned int>(fake.utilization.size()) + fake.probeExtra;
        return *count && !fake.probeSuccess ? InsufficientSize : Success;
    }
    ++fake.reads;
    if (fake.failRead) {
        samples[0] = {999, 999, 99, 99, 99, 99};
        return 4;
    }
    if (fake.oversizedSuccess) {
        ++*count;
        return Success;
    }
    if (fake.invalidGrowth) return InsufficientSize;
    if (*count < fake.utilization.size()) {
        *count = static_cast<unsigned int>(fake.utilization.size());
        return InsufficientSize;
    }
    std::copy(fake.utilization.begin(), fake.utilization.end(), samples);
    *count = static_cast<unsigned int>(fake.utilization.size());
    return Success;
}

int fakeCompute(void* device, unsigned int* count, ProcessInfo* infos)
{
    fake.parametersCorrect &= device == fake.device && count;
    if (!count) return 2;
    if (fake.computeError != Success) return fake.computeError;
    if (!infos) {
        ++fake.probes;
        fake.parametersCorrect &= *count == 0;
        *count = fake.grow ? 1 : static_cast<unsigned int>(fake.compute.size()) + fake.probeExtra;
        return *count && !fake.probeSuccess ? InsufficientSize : Success;
    }
    ++fake.reads;
    if (fake.failRead) {
        infos[0] = {999, 999, 99, 99};
        return 4;
    }
    if (fake.oversizedSuccess) {
        ++*count;
        return Success;
    }
    if (fake.invalidGrowth) return InsufficientSize;
    if (*count < fake.compute.size()) {
        *count = static_cast<unsigned int>(fake.compute.size());
        return InsufficientSize;
    }
    std::copy(fake.compute.begin(), fake.compute.end(), infos);
    *count = static_cast<unsigned int>(fake.compute.size());
    return Success;
}
static_assert(std::is_same_v<decltype(&fakeUtilization), GetUtilization>);
static_assert(std::is_same_v<decltype(&fakeCompute), GetComputeProcesses>);
}

class NvmlProcessApiTest : public QObject {
    Q_OBJECT
private slots:
    void init()
    {
        fake = {};
        fake.device = &fake;
        fake.timestamp = 0x123456789abcdef0ULL;
    }

    void referenceAbi()
    {
        static_assert(std::is_same_v<decltype(UtilizationSample::pid), unsigned int>);
        static_assert(std::is_same_v<decltype(UtilizationSample::timeStamp), unsigned long long>);
        static_assert(std::is_same_v<decltype(UtilizationSample::smUtil), unsigned int>);
        static_assert(std::is_same_v<decltype(UtilizationSample::memUtil), unsigned int>);
        static_assert(std::is_same_v<decltype(UtilizationSample::encUtil), unsigned int>);
        static_assert(std::is_same_v<decltype(UtilizationSample::decUtil), unsigned int>);
        static_assert(std::is_same_v<decltype(ProcessInfo::pid), unsigned int>);
        static_assert(std::is_same_v<decltype(ProcessInfo::usedGpuMemory), unsigned long long>);
        static_assert(std::is_same_v<decltype(ProcessInfo::gpuInstanceId), unsigned int>);
        static_assert(std::is_same_v<decltype(ProcessInfo::computeInstanceId), unsigned int>);
        // NVML Linux x86_64 reference layout; 32-bit ABIs may align uint64 to 4.
        QCOMPARE(sizeof(unsigned int), size_t(4));
        QCOMPARE(sizeof(unsigned long long), size_t(8));
        const size_t wideOffset = alignof(unsigned long long) == 8 ? 8 : 4;
        QCOMPARE(offsetof(UtilizationSample, pid), size_t(0));
        QCOMPARE(offsetof(UtilizationSample, timeStamp), wideOffset);
        QCOMPARE(offsetof(UtilizationSample, smUtil), wideOffset + 8);
        QCOMPARE(offsetof(UtilizationSample, memUtil), wideOffset + 12);
        QCOMPARE(offsetof(UtilizationSample, encUtil), wideOffset + 16);
        QCOMPARE(offsetof(UtilizationSample, decUtil), wideOffset + 20);
        QCOMPARE(sizeof(UtilizationSample), wideOffset + 24);
        QCOMPARE(offsetof(ProcessInfo, pid), size_t(0));
        QCOMPARE(offsetof(ProcessInfo, usedGpuMemory), wideOffset);
        QCOMPARE(offsetof(ProcessInfo, gpuInstanceId), wideOffset + 8);
        QCOMPARE(offsetof(ProcessInfo, computeInstanceId), wideOffset + 12);
        QCOMPARE(sizeof(ProcessInfo), wideOffset + 16);
    }

    void probeReadAndStride_data()
    {
        QTest::addColumn<bool>("grow");
        QTest::newRow("stable-count") << false;
        QTest::newRow("growing-count") << true;
    }

    void probeReadAndStride()
    {
        QFETCH(bool, grow);
        fake.grow = grow;
        for (unsigned int i = 0; i < 257; ++i) {
            fake.utilization.push_back({1000 + i, 0x100000000ULL + i, i, i + 1, i + 2, i + 3});
            fake.compute.push_back({1000 + i, 0x200000000ULL + i, 300 + i, 400 + i});
        }
        const auto util = readUtilization(fakeUtilization, fake.device, fake.timestamp);
        const auto memory = readCompute(fakeCompute, fake.device);
        QVERIFY(util.success());
        QVERIFY(memory.success());
        QCOMPARE(util.records.size(), size_t(257));
        QCOMPARE(memory.records.size(), size_t(257));
        QVERIFY(fake.parametersCorrect);
        QCOMPARE(fake.probes, 2U);
        QCOMPARE(fake.reads, grow ? 4U : 2U);
        for (unsigned int i = 0; i < 257; ++i) {
            const auto& u = util.records[i];
            QCOMPARE(u.pid, 1000 + i);
            QCOMPARE(u.timeStamp, 0x100000000ULL + i);
            QCOMPARE(u.smUtil, i);
            QCOMPARE(u.memUtil, i + 1);
            QCOMPARE(u.encUtil, i + 2);
            QCOMPARE(u.decUtil, i + 3);
            const auto& m = memory.records[i];
            QCOMPARE(m.pid, 1000 + i);
            QCOMPARE(m.usedGpuMemory, 0x200000000ULL + i);
            QCOMPARE(m.gpuInstanceId, 300 + i);
            QCOMPARE(m.computeInstanceId, 400 + i);
        }
    }

    void failures_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("permission-denied") << 0;
        QTest::newRow("unsupported") << 1;
        QTest::newRow("oversized-success") << 2;
        QTest::newRow("non-growing-insufficient-size") << 3;
        QTest::newRow("partial-write-error") << 4;
    }

    void failures()
    {
        QFETCH(int, mode);
        fake.utilization = {{42, 300, 15, 1, 2, 3}};
        fake.compute = {{42, 400, 1, 2}};
        fake.utilizationError = fake.computeError = mode == 0 ? 4 : mode == 1 ? 3 : Success;
        fake.oversizedSuccess = mode == 2;
        fake.invalidGrowth = mode == 3;
        fake.failRead = mode == 4;
        const auto util = readUtilization(fakeUtilization, fake.device, fake.timestamp);
        const auto memory = readCompute(fakeCompute, fake.device);
        QVERIFY(!util.success());
        QVERIFY(!memory.success());
        QVERIFY(util.records.empty());
        QVERIFY(memory.records.empty());
        QCOMPARE(util.status, mode == 2 || mode == 3 ? ReadStatus::InvalidCount : ReadStatus::ApiError);
        QCOMPARE(memory.status, util.status);
        if (mode == 0 || mode == 1 || mode == 4) {
            QCOMPARE(util.error, mode == 1 ? 3 : 4);
            QCOMPARE(memory.error, util.error);
        }
        QHash<quint64, GpuProcs::ProcGpu> out;
        unsigned long long cursor = 55;
        mergeDeviceSamples(out, util, memory, cursor);
        QVERIFY(out.isEmpty());
        QCOMPARE(cursor, 55ULL);
    }

    void independentSymbols_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("missing-utilization") << 0;
        QTest::newRow("unsupported-utilization") << 1;
        QTest::newRow("missing-compute") << 2;
        QTest::newRow("denied-utilization") << 3;
        QTest::newRow("denied-compute") << 4;
    }

    void independentSymbols()
    {
        QFETCH(int, mode);
        fake.utilization = {{42, 300, 15, 1, 2, 3}};
        fake.compute = {{42, 400, 1, 2}};
        fake.utilizationError = mode == 1 ? 3 : mode == 3 ? 4 : Success;
        fake.computeError = mode == 4 ? 4 : Success;
        const auto util = readUtilization(mode == 0 ? nullptr : fakeUtilization, fake.device, fake.timestamp);
        const auto memory = readCompute(mode == 2 ? nullptr : fakeCompute, fake.device);
        if (mode == 0) QCOMPARE(util.status, ReadStatus::MissingSymbol);
        if (mode == 2) QCOMPARE(memory.status, ReadStatus::MissingSymbol);
        QHash<quint64, GpuProcs::ProcGpu> out;
        unsigned long long cursor = 55;
        mergeDeviceSamples(out, util, memory, cursor);
        QCOMPARE(out.size(), 1);
        QVERIFY(out[42].valid);
        const bool hasUtil = mode == 2 || mode == 4;
        QCOMPARE(out[42].busyPct, hasUtil ? 15.0 : -1.0);
        QCOMPARE(out[42].memBytes, hasUtil ? quint64(0) : quint64(400));
        QCOMPARE(out[42].nvmlTimestamp, hasUtil ? 300ULL : 0ULL);
        QCOMPARE(cursor, hasUtil ? 300ULL : 55ULL);
    }

    void latestSampleAndMultipleDevices()
    {
        QHash<quint64, GpuProcs::ProcGpu> out;
        unsigned long long firstCursor = 100;
        unsigned long long secondCursor = 200;
        fake.utilization = {{42, 500, 20, 1, 2, 3}, {42, 300, 90, 4, 5, 6}, {7, 600, 0, 0, 0, 0}};
        fake.compute = {{42, 400, 1, 2}, {7, ValueNotAvailable, 1, 2}};
        auto util = readUtilization(fakeUtilization, fake.device, fake.timestamp);
        auto memory = readCompute(fakeCompute, fake.device);
        mergeDeviceSamples(out, util, memory, firstCursor);
        QCOMPARE(out[42].busyPct, 20.0);
        QCOMPARE(out[42].nvmlTimestamp, 500ULL);
        QCOMPARE(out[7].busyPct, 0.0);
        QCOMPARE(out[7].memBytes, quint64(0));
        QCOMPARE(firstCursor, 600ULL);

        int secondDevice;
        fake.device = &secondDevice;
        fake.utilization = {{42, 700, 40, 0, 0, 0}};
        fake.compute = {{42, 500, 1, 2}, {8, 900, 1, 2}, {9, ValueNotAvailable, 1, 2}};
        util = readUtilization(fakeUtilization, fake.device, fake.timestamp);
        memory = readCompute(fakeCompute, fake.device);
        mergeDeviceSamples(out, util, memory, secondCursor);
        QCOMPARE(out[42].busyPct, 40.0);
        QCOMPARE(out[42].memBytes, quint64(900));
        QCOMPARE(out[42].nvmlTimestamp, 700ULL);
        QCOMPARE(out[8].busyPct, -1.0);
        QCOMPARE(out[8].memBytes, quint64(900));
        QVERIFY(!out.contains(9));
        QCOMPARE(secondCursor, 700ULL);
        QCOMPARE(firstCursor, 600ULL);
        QVERIFY(fake.parametersCorrect);

        // A newer, lower value on another device must not replace the maximum
        // or attach an unrelated timestamp to it.
        fake.utilization = {{42, 800, 10, 0, 0, 0}};
        fake.compute = {{42, ValueNotAvailable, 1, 2}};
        unsigned long long thirdCursor = 0;
        mergeDeviceSamples(out, readUtilization(fakeUtilization, fake.device, fake.timestamp),
                           readCompute(fakeCompute, fake.device), thirdCursor);
        QCOMPARE(out[42].busyPct, 40.0);
        QCOMPARE(out[42].memBytes, quint64(900));
        QCOMPARE(out[42].nvmlTimestamp, 700ULL);
        QCOMPARE(thirdCursor, 800ULL);
    }

    void cursorRoundTrip()
    {
        unsigned long long cursor = fake.timestamp;
        fake.utilization = {{42, cursor + 50, 15, 0, 0, 0}};
        QHash<quint64, GpuProcs::ProcGpu> out;
        mergeDeviceSamples(out, readUtilization(fakeUtilization, fake.device, cursor), {}, cursor);
        QCOMPARE(cursor, fake.timestamp + 50);
        fake.timestamp = cursor;
        fake.utilization = {{42, cursor + 10, 5, 0, 0, 0}};
        out.clear();
        mergeDeviceSamples(out, readUtilization(fakeUtilization, fake.device, cursor), {}, cursor);
        QCOMPARE(cursor, fake.timestamp + 10);
        QCOMPARE(out[42].nvmlTimestamp, cursor);
        QCOMPARE(out[42].busyPct, 5.0);
        QVERIFY(fake.parametersCorrect);
    }

    void shrinkingCount_data()
    {
        QTest::addColumn<bool>("probeSuccess");
        QTest::newRow("insufficient-size-probe") << false;
        QTest::newRow("success-probe") << true;
    }

    void shrinkingCount()
    {
        QFETCH(bool, probeSuccess);
        fake.probeSuccess = probeSuccess;
        fake.probeExtra = 10;
        fake.utilization = {{42, 300, 15, 1, 2, 3}};
        fake.compute = {{42, 400, 1, 2}};
        const auto util = readUtilization(fakeUtilization, fake.device, fake.timestamp);
        const auto memory = readCompute(fakeCompute, fake.device);
        QVERIFY(util.success());
        QVERIFY(memory.success());
        QCOMPARE(util.records.size(), size_t(1));
        QCOMPARE(memory.records.size(), size_t(1));
        QCOMPARE(util.records[0].pid, 42U);
        QCOMPARE(memory.records[0].pid, 42U);
        QVERIFY(fake.parametersCorrect);
    }

    void emptySuccess()
    {
        const auto util = readUtilization(fakeUtilization, fake.device, fake.timestamp);
        const auto memory = readCompute(fakeCompute, fake.device);
        QVERIFY(util.success());
        QVERIFY(memory.success());
        QVERIFY(util.records.empty());
        QVERIFY(memory.records.empty());
        QCOMPARE(fake.reads, 0U);
        QHash<quint64, GpuProcs::ProcGpu> out;
        unsigned long long cursor = 55;
        mergeDeviceSamples(out, util, memory, cursor);
        QCOMPARE(cursor, 55ULL);
        QVERIFY(out.isEmpty());
    }

    void identityWarmupAndReuse()
    {
        DeviceState state;
        QHash<quint64, GpuProcs::ProcGpu> out;
        Identities live{{42, 0}};
        ReadResult<UtilizationSample> utilization{ReadStatus::Success, Success, {{42, 500, 90, 0, 0, 0}}};
        ReadResult<ProcessInfo> compute{ReadStatus::Success, Success, {{42, 400, 0, 0}}};
        mergeIdentitySamples(out, live, live, utilization, compute, state);
        QCOMPARE(out[42].busyPct, -1.0); QCOMPARE(out[42].memBytes, quint64(400));
        QCOMPARE(out[42].startTicks, quint64(0)); QCOMPARE(state.lastSeenTimestamp, 500ULL);
        out.clear();
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QVERIFY(out.isEmpty()); // replaying the baseline cannot publish utilization
        utilization.records = {{42, 501, 25, 0, 0, 0}, {42, 500, 90, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QCOMPARE(out[42].busyPct, 25.0); QCOMPARE(out[42].nvmlTimestamp, 501ULL);

        // Reuse without an intervening missing scan still requires fresh warmup.
        live[42] = 9007199254740993ULL;
        utilization.records = {{42, 600, 99, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, compute, state);
        QCOMPARE(out[42].startTicks, quint64(9007199254740993ULL));
        QCOMPARE(out[42].busyPct, -1.0); QCOMPARE(out[42].memBytes, quint64(400));
        out.clear();
        utilization.records = {{42, 601, 10, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QCOMPARE(out[42].busyPct, 10.0);

        // An observed absence removes baseline and any earlier device result,
        // even if the old buffered sample is still returned by the driver.
        mergeIdentitySamples(out, {}, {}, utilization, compute, state);
        QVERIFY(out.isEmpty()); QVERIFY(state.processes.isEmpty());
        live[42] = 9007199254740994ULL;
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QVERIFY(out.isEmpty());
        utilization.records = {{42, 602, 7, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QCOMPARE(out[42].busyPct, 7.0);
        QCOMPARE(out[42].startTicks, quint64(9007199254740994ULL));
    }

    void identityBracketingAndFailedReads()
    {
        DeviceState state;
        QHash<quint64, GpuProcs::ProcGpu> out;
        const Identities before{{42, 10}, {7, 70}, {8, 80}};
        const Identities after{{42, 20}, {8, 80}};
        ReadResult<UtilizationSample> utilization{ReadStatus::Success, Success,
            {{42, 500, 90, 0, 0, 0}, {7, 500, 80, 0, 0, 0}, {8, 500, 10, 0, 0, 0}}};
        ReadResult<ProcessInfo> compute{ReadStatus::Success, Success,
            {{42, 400, 0, 0}, {7, 500, 0, 0}, {8, 600, 0, 0}}};
        mergeIdentitySamples(out, before, after, utilization, compute, state);
        QCOMPARE(out.size(), 1); QVERIFY(out.contains(8));
        QCOMPARE(out[8].startTicks, quint64(80)); QCOMPARE(out[8].busyPct, -1.0);
        QVERIFY(!state.processes.contains(42)); QVERIFY(!state.processes.contains(7));
        QCOMPARE(state.lastSeenTimestamp, 500ULL);
        out.clear();
        utilization.status = ReadStatus::ApiError;
        utilization.records = {{8, 999, 99, 0, 0, 0}}; // ignored partial result
        mergeIdentitySamples(out, after, after, utilization, compute, state);
        QCOMPARE(out[8].busyPct, -1.0); QCOMPARE(out[8].memBytes, quint64(600));
        QCOMPARE(state.lastSeenTimestamp, 500ULL);
        out.clear();
        utilization.status = ReadStatus::Success;
        utilization.records = {{8, 501, 15, 0, 0, 0}};
        compute.status = ReadStatus::ApiError;
        mergeIdentitySamples(out, after, after, utilization, compute, state);
        QCOMPARE(out.size(), 1); QCOMPARE(out[8].busyPct, 15.0);
        QCOMPARE(out[8].memBytes, quint64(0));
    }

    void identityDevicesKeepIndependentBaselines()
    {
        DeviceState first, second;
        QHash<quint64, GpuProcs::ProcGpu> out;
        const Identities live{{42, 10}};
        ReadResult<UtilizationSample> utilization{ReadStatus::Success, Success, {{42, 100, 90, 0, 0, 0}}};
        ReadResult<ProcessInfo> compute{ReadStatus::Success, Success, {{42, 400, 0, 0}}};
        mergeIdentitySamples(out, live, live, utilization, compute, first);
        utilization.records = {{42, 700, 80, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, compute, second);
        QCOMPARE(out[42].busyPct, -1.0); QCOMPARE(out[42].memBytes, quint64(800));
        out.clear();
        utilization.records = {{42, 101, 20, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, compute, first);
        utilization.records = {{42, 701, 40, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, compute, second);
        QCOMPARE(out[42].busyPct, 40.0); QCOMPARE(out[42].memBytes, quint64(800));
        QCOMPARE(out[42].nvmlTimestamp, 701ULL); QCOMPARE(out[42].startTicks, quint64(10));
        QCOMPARE(first.lastSeenTimestamp, 101ULL); QCOMPARE(second.lastSeenTimestamp, 701ULL);
        // A later device sees reuse: the earlier device's result is discarded.
        mergeIdentitySamples(out, live, {{42, 20}}, utilization, compute, second);
        QVERIFY(out.isEmpty()); QVERIFY(second.processes.isEmpty());
    }

    void identityComputeOnlyBeforeFirstUtilization()
    {
        DeviceState state;
        QHash<quint64, GpuProcs::ProcGpu> out;
        const Identities live{{42, 10}};
        const ReadResult<ProcessInfo> compute{ReadStatus::Success, Success, {{42, 400, 0, 0}}};
        mergeIdentitySamples(out, live, live, {}, compute, state);
        QCOMPARE(out[42].busyPct, -1.0); QCOMPARE(out[42].memBytes, quint64(400));
        QCOMPARE(out[42].startTicks, quint64(10));
        out.clear();
        ReadResult<UtilizationSample> utilization{ReadStatus::Success, Success, {{42, 100, 90, 0, 0, 0}}};
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QVERIFY(out.isEmpty()); // first actual sample still needs a baseline
        utilization.records = {{42, 101, 5, 0, 0, 0}};
        mergeIdentitySamples(out, live, live, utilization, {}, state);
        QCOMPARE(out[42].busyPct, 5.0);
    }
};

QTEST_GUILESS_MAIN(NvmlProcessApiTest)
#include "nvml_process_api.moc"
