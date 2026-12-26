/*
 * vostop — CollectorWorker.
 *
 * Naturalized btop Runner loop: owns ALL stolen collector state on a worker
 * QThread; a poll QTimer (TopConfig-driven interval, default 1000 ms) drives
 * the stolen collectors every tick and emits queued snapshot signals to the
 * GUI thread. No collector code ever runs on the GUI thread.
 */
#pragma once

#include <QObject>
#include <QTimer>

#include "snapshots.h"
#include "../collect/psi.h"
#include "ProcessIdentity.h"

class CollectorWorker : public QObject {
	Q_OBJECT

public:
	explicit CollectorWorker(QObject* parent = nullptr);

public slots:
	void start();   //? invoked via queued connection on the worker thread
	void stop();
	void selectProcess(Proc::Identity identity, quint64 generation);
	void gatherOpenFiles(Proc::Identity identity, quint64 generation);
	void applyInterval(); //? poll-interval setting changed (phase 6)

signals:
	void cpuUpdated(const CpuSnapshot& snapshot);
	void memUpdated(const MemSnapshot& snapshot);
	void procUpdated(const ProcSnapshot& snapshot);
	void procDetailUpdated(const ProcDetailSnapshot& detail);
	void openFilesUpdated(const OpenFilesSnapshot& openFiles);
	void diskUpdated(const DiskSnapshot& snapshot);
	void netUpdated(const NetSnapshot& snapshot);
	void gpuUpdated(const GpuSnapshot& snapshot);
	void sensorsUpdated(const SensorsSnapshot& snapshot);

private slots:
	void tick();

private:
	//* Win-TM Performance fields: tiny per-tick reads (/proc/meminfo four keys,
	//* /proc/sys/fs/file-nr field 1)
	static quint64 readMeminfoKib(const std::string& key);
	void syncDetailTarget();

	QTimer m_timer;
	Proc::Identity m_selectedIdentity;
	quint64 m_selectionGeneration = 0;
	bool m_psiAvailable = false;
	QList<double> m_cpuPressureHistory, m_memPressureHistory, m_ioPressureHistory;
	quint64 m_tickCounter = 0;
	quint64 m_commitPeak = 0; //? Win-TM: running max of Committed_AS (resets on restart)
	//? Phase-6 perf gate: rolling averages (ms) for the phase doc's overhead record
	double m_collectMs = 0.0, m_rowsMs = 0.0, m_ioMs = 0.0, m_fdinfoMs = 0.0;
};
