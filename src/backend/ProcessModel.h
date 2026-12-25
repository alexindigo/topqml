/*
 * vostop — ProcessModel: delta-driven flat table over the stolen proc scan.
 *
 * QAbstractTableModel (per-column delegates in QML; a list model would render
 * the whole row inside every cell). Rows are keyed by pid; per tick the
 * snapshot is diffed against the previous one → insert/remove only the
 * difference, dataChanged for changed roles only (never a full reset —
 * selection and scroll survive by construction).
 */
#pragma once

#include <QAbstractTableModel>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QVariantMap>
#include <QtQmlIntegration/qqmlintegration.h>

QT_BEGIN_NAMESPACE
class QQmlEngine;
class QJSEngine;
QT_END_NAMESPACE

#include "snapshots.h"
#include "ProcessIdentity.h"
#include "ProcessActions.h"

class ProcessModel : public QAbstractTableModel {
	Q_OBJECT
	QML_SINGLETON
	QML_ELEMENT
	//? Stolen-scan accounting: total − filtered (status line)
	Q_PROPERTY(int numpids READ numpids NOTIFY totalsChanged FINAL)
	Q_PROPERTY(int totalProcs READ totalProcs NOTIFY totalsChanged FINAL)
	Q_PROPERTY(quint64 threadsTotal READ threadsTotal NOTIFY totalsChanged FINAL)
	// Selection tracks an incarnation; selectedPid is a compatibility/display API.
	Q_PROPERTY(quint64 selectedPid READ selectedPid WRITE setSelectedPid NOTIFY selectedPidChanged FINAL)
	Q_PROPERTY(QString selectedIdentity READ selectedIdentity NOTIFY selectedIdentityChanged FINAL)
	Q_PROPERTY(QVariantMap lastActionResult READ lastActionResult NOTIFY lastActionResultChanged FINAL)
	// Detail readout for the selected incarnation (stolen _collect_details).
	Q_PROPERTY(bool detailValid READ detailValid NOTIFY detailChanged FINAL)
	Q_PROPERTY(QString detailName READ detailName NOTIFY detailChanged FINAL)
	Q_PROPERTY(QString detailStatus READ detailStatus NOTIFY detailChanged FINAL)
	Q_PROPERTY(QString detailElapsed READ detailElapsed NOTIFY detailChanged FINAL)
	Q_PROPERTY(QString detailParent READ detailParent NOTIFY detailChanged FINAL)
	Q_PROPERTY(quint64 detailPpid READ detailPpid NOTIFY detailChanged FINAL)
	Q_PROPERTY(quint64 detailMemBytes READ detailMemBytes NOTIFY detailChanged FINAL)
	Q_PROPERTY(quint64 detailThreads READ detailThreads NOTIFY detailChanged FINAL)
	Q_PROPERTY(QString detailState READ detailState NOTIFY detailChanged FINAL)
	// Open files of the selected incarnation (read on selection, no polling).
	Q_PROPERTY(QStringList openFiles READ openFiles NOTIFY openFilesChanged FINAL)
	Q_PROPERTY(bool openFilesValid READ openFilesValid NOTIFY openFilesChanged FINAL)
	Q_PROPERTY(QString openFilesError READ openFilesError NOTIFY openFilesChanged FINAL)
	//? Per-process GPU column appears only when a backend probe succeeded (phase 5)
	Q_PROPERTY(bool gpuColumnVisible READ gpuColumnVisible NOTIFY gpuColumnChanged FINAL)

public:
	//* Columns (header + per-column delegates); ppid is a plain column (tree cut)
	enum Columns {
		NameCol = 0,
		CpuCol,
		MemCol,
		UserCol,
		ThreadsCol,
		StateCol,
		PpidCol,
		GpuCol, //? present only while gpuColumnVisible (dynamic column insert)
		ColumnCount,
	};
	Q_ENUM(Columns)

	//* Role-based access for the proxy filter (btop matches_filter core)
	enum Roles {
		PidRole = Qt::UserRole + 1,
		NameRole,
		CmdRole,
		CpuPctRole,
		MemBytesRole,
		UserRole,
		ThreadsRole,
		StateRole,
		PpidRole,
		IoReadRateRole,
		IoWriteRateRole,
		IoKnownRole,
		CategoryRole,
		GpuPctRole, //? per-process GPU busy% (−1 → "—")
		IdentityRole,
	};
	Q_ENUM(Roles)

private:
	explicit ProcessModel(QObject* parent = nullptr);

public:

	//* Process-wide singleton instance (worker connects to it, QML displays it)
	static ProcessModel& instance();
	//* QML singleton provider — returns the same instance the worker feeds
	static ProcessModel* create(QQmlEngine* engine, QJSEngine* jsEngine);

	int rowCount(const QModelIndex& parent = QModelIndex()) const override;
	int columnCount(const QModelIndex& parent = QModelIndex()) const override;
	QVariant data(const QModelIndex& index, int role) const override;
	QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
	QHash<int, QByteArray> roleNames() const override;

	int numpids() const { return m_numpids; }
	int totalProcs() const { return m_totalProcs; }
	quint64 threadsTotal() const { return m_threadsTotal; }
	quint64 selectedPid() const { return m_selectedIdentity.pid; }
	QString selectedIdentity() const { return QString::fromStdString(Proc::identityToken(m_selectedIdentity)); }
	void setSelectedPid(quint64 pid);
	Q_INVOKABLE bool selectIdentity(const QString& identity);
	Q_INVOKABLE QVariantMap captureSelectedTarget() const;
	QVariantMap lastActionResult() const { return m_actions.lastResult(); }
	Q_INVOKABLE bool endProcess(const QString& identity, const QString& capturedName = {});
	Q_INVOKABLE bool reniceIdentity(const QString& identity, int priority);

	bool detailValid() const;
	QString detailName() const { return detailValid() ? m_detail.name : QString{}; }
	QString detailStatus() const { return detailValid() ? m_detail.status : QString{}; }
	QString detailElapsed() const { return detailValid() ? m_detail.elapsed : QString{}; }
	QString detailParent() const { return detailValid() ? m_detail.parent : QString{}; }
	quint64 detailPpid() const { return detailValid() ? m_detail.ppid : 0; }
	quint64 detailMemBytes() const { return detailValid() ? m_detail.memBytes : 0; }
	quint64 detailThreads() const { return detailValid() ? m_detail.threads : 0; }
	QString detailState() const { return detailValid() ? QString(QChar(m_detail.state)) : QString{}; }
	bool openFilesValid() const;
	QStringList openFiles() const { return openFilesValid() ? m_openFiles.files : QStringList{}; }
	QString openFilesError() const { return m_openFiles.error; }
	bool gpuColumnVisible() const { return m_gpuColumnVisible; }

public slots:
	void update(const ProcSnapshot& snapshot);
	void detailUpdated(const ProcDetailSnapshot& detail);
	void openFilesUpdated(const OpenFilesSnapshot& openFiles);

	//* Actions (own-user processes only; plan.md §9 Q1)
	Q_INVOKABLE bool killProcess(quint64 pid, int signal);
	Q_INVOKABLE bool renice(quint64 pid, int priority);
	//* Request open-files read for a pid (worker reads, emits openFilesUpdated)
	Q_INVOKABLE void requestOpenFiles(quint64 pid);

signals:
	void totalsChanged();
	void selectedPidChanged();
	void selectedIdentityChanged();
	void lastActionResultChanged();
	void detailChanged();
	void openFilesChanged();
	void gpuColumnChanged();

private:
	friend class CollectorContracts; // Direct-reply fixtures stamp the current request generations.
	const ProcSnapshot::Row* liveRow(Proc::Identity identity) const;
	void changeSelection(Proc::Identity identity);
	ProcessActions::Target actionTarget(const QString& identity, const QString& capturedName = {}) const;
	ProcessActions::Target actionTargetForPid(quint64 pid) const;
	ProcessActions m_actions;
	QList<ProcSnapshot::Row> m_rows;
	QHash<quint64, int> m_rowByPid;
	int m_numpids = 0;
	int m_totalProcs = 0;
	quint64 m_threadsTotal = 0;
	Proc::Identity m_selectedIdentity;
	quint64 m_selectionGeneration = 0, m_openFilesGeneration = 0;

	ProcDetailSnapshot m_detail;
	OpenFilesSnapshot m_openFiles;
	bool m_gpuColumnVisible = false;
	double m_gpuTopPct = -1.0;
};
