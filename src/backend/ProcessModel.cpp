/*
 * vostop — ProcessModel (implementation). QAbstractTableModel: per-column
 * delegates in QML; role-based access kept for the proxy's filter core.
 */
#include "ProcessModel.h"

#include "TopEngine.h"
#include "../collect/proc.h"

#include <QQmlEngine>
#include <algorithm>
#include <limits>

namespace {
Proc::Identity rowIdentity(const ProcSnapshot::Row& row) {
	if (row.pid == 0 || row.pid > quint64(std::numeric_limits<pid_t>::max())) return {};
	return {static_cast<pid_t>(row.pid), row.startTicks};
}
}

ProcessModel::ProcessModel(QObject* parent)
	: QAbstractTableModel(parent), m_actions(this) {
	connect(&m_actions, &ProcessActions::resultChanged, this, &ProcessModel::lastActionResultChanged);
	TopEngine::ensureStarted();
}

ProcessModel& ProcessModel::instance() {
	static ProcessModel inst;
	return inst;
}

ProcessModel* ProcessModel::create(QQmlEngine* engine, QJSEngine* jsEngine) {
	Q_UNUSED(engine);
	Q_UNUSED(jsEngine);
	ProcessModel* obj = &instance();
	QQmlEngine::setObjectOwnership(obj, QQmlEngine::CppOwnership);
	return obj;
}

int ProcessModel::rowCount(const QModelIndex& parent) const {
	return parent.isValid() ? 0 : m_rows.size();
}

int ProcessModel::columnCount(const QModelIndex& parent) const {
	//? GPU column present only when a backend produced per-pid data (phase 5)
	return parent.isValid() ? 0 : (m_gpuColumnVisible ? ColumnCount : GpuCol);
}

QVariant ProcessModel::data(const QModelIndex& index, int role) const {
	if (not index.isValid() or index.row() >= m_rows.size())
		return {};
	const auto& r = m_rows.at(index.row());

	//? Role-based access (proxy filter core); falls through to per-column for DisplayRole
	if (role != Qt::DisplayRole) {
		switch (role) {
		case PidRole: return static_cast<qulonglong>(r.pid);
		case IdentityRole: return QString::fromStdString(Proc::identityToken(rowIdentity(r)));
		case NameRole: return r.name;
		case CmdRole: return r.cmd;
		case CpuPctRole: return r.cpuPct;
		case MemBytesRole: return static_cast<qulonglong>(r.memBytes);
		case UserRole: return r.user;
		case ThreadsRole: return static_cast<qulonglong>(r.threads);
		case StateRole: return QChar(r.state);
		case PpidRole: return static_cast<qulonglong>(r.ppid);
		case IoReadRateRole: return r.ioReadRate;
		case IoWriteRateRole: return r.ioWriteRate;
		case IoKnownRole: return r.ioKnown;
		case CategoryRole: return r.category;
		case GpuPctRole: return r.gpuPct;
		}
		return {};
	}

	//? Per-column display
	switch (index.column()) {
	case NameCol: return r.name;
	case CpuCol: return r.cpuPct;
	case MemCol: return static_cast<qulonglong>(r.memBytes);
	case UserCol: return r.user;
	case ThreadsCol: return static_cast<qulonglong>(r.threads);
	case StateCol: return QChar(r.state);
	case PpidCol: return static_cast<qulonglong>(r.ppid);
	case GpuCol: return r.gpuPct >= 0.0 ? r.gpuPct : QVariant(); //? "—" via delegate when invalid
	}
	return {};
}

QVariant ProcessModel::headerData(int section, Qt::Orientation orientation, int role) const {
	if (orientation != Qt::Horizontal or role != Qt::DisplayRole)
		return {};
	switch (section) {
	case NameCol: return tr("name");
	case CpuCol: return tr("cpu%");
	case MemCol: return tr("memory");
	case UserCol: return tr("user");
	case ThreadsCol: return tr("thr");
	case StateCol: return tr("state");
	case PpidCol: return tr("ppid");
	case GpuCol: return tr("gpu%");
	}
	return {};
}

QHash<int, QByteArray> ProcessModel::roleNames() const {
	return {
		{Qt::DisplayRole, "display"},
		{PidRole, "pid"},
		{IdentityRole, "identity"},
		{NameRole, "name"},
		{CmdRole, "cmd"},
		{CpuPctRole, "cpuPct"},
		{MemBytesRole, "memBytes"},
		{UserRole, "user"},
		{ThreadsRole, "threads"},
		{StateRole, "state"},
		{PpidRole, "ppid"},
		{IoReadRateRole, "ioReadRate"},
		{IoWriteRateRole, "ioWriteRate"},
		{IoKnownRole, "ioKnown"},
		{CategoryRole, "category"},
		{GpuPctRole, "gpuPct"},
	};
}

void ProcessModel::setSelectedPid(quint64 pid) {
	const int row = m_rowByPid.value(pid, -1);
	const auto identity = row >= 0 ? rowIdentity(m_rows.at(row)) : Proc::Identity{};
	changeSelection(liveRow(identity) ? identity : Proc::Identity{});
}

const ProcSnapshot::Row* ProcessModel::liveRow(Proc::Identity identity) const {
	if (identity.pid <= 0) return nullptr;
	const int row = m_rowByPid.value(identity.pid, -1);
	if (row < 0) return nullptr;
	const auto& value = m_rows.at(row);
	return rowIdentity(value) == identity && Proc::isLiveState(value.state) ? &value : nullptr;
}

bool ProcessModel::selectIdentity(const QString& token) {
	if (token.isEmpty()) { changeSelection({}); return true; }
	const auto identity = Proc::parseIdentity(token.toStdString());
	if (!identity || !liveRow(*identity)) return false;
	changeSelection(*identity);
	return true;
}

void ProcessModel::changeSelection(Proc::Identity identity) {
	if (identity == m_selectedIdentity) return;
	const auto oldPid = selectedPid();
	m_selectedIdentity = identity;
	++m_selectionGeneration;
	++m_openFilesGeneration;
	m_detail = {};
	m_openFiles = {};
	TopEngine::selectProcess(identity, m_selectionGeneration);
	if (oldPid != selectedPid()) emit selectedPidChanged();
	emit selectedIdentityChanged();
	emit detailChanged();
	emit openFilesChanged();
	if (identity.pid > 0) requestOpenFiles(identity.pid);
}

QVariantMap ProcessModel::captureSelectedTarget() const {
	const auto* row = liveRow(m_selectedIdentity);
	if (!row) return {};
	return {{"identity", selectedIdentity()}, {"pid", QVariant::fromValue(row->pid)}, {"name", row->name}};
}

bool ProcessModel::detailValid() const {
	return m_detail.valid && liveRow(m_selectedIdentity)
		&& m_detail.pid == selectedPid() && m_detail.startTicks == m_selectedIdentity.startTicks
		&& m_detail.generation == m_selectionGeneration && Proc::isLiveState(m_detail.state);
}

bool ProcessModel::openFilesValid() const {
	return m_openFiles.valid && liveRow(m_selectedIdentity)
		&& m_openFiles.pid == selectedPid() && m_openFiles.startTicks == m_selectedIdentity.startTicks
		&& m_openFiles.generation == m_openFilesGeneration;
}

void ProcessModel::update(const ProcSnapshot& snapshot) {
	if (!snapshot.valid) return;
	// Invalidate before publishing row mutations so observers cannot capture a reused target.
	const bool selectedSurvives = std::any_of(snapshot.rows.cbegin(), snapshot.rows.cend(), [this](const auto& row) {
		return rowIdentity(row) == m_selectedIdentity && Proc::isLiveState(row.state);
	});
	if (!selectedSurvives) changeSelection({});
	//? pid-keyed diff: insert/remove only the difference, dataChanged for changed roles
	QHash<quint64, int> newRowByPid;
	newRowByPid.reserve(snapshot.rows.size());
	for (int i = 0; i < snapshot.rows.size(); ++i)
		newRowByPid.insert(snapshot.rows.at(i).pid, i);

	//? Removals (iterate descending so indices stay valid)
	for (int i = m_rows.size() - 1; i >= 0; --i) {
		if (not newRowByPid.contains(m_rows.at(i).pid)) {
			beginRemoveRows(QModelIndex(), i, i);
			const quint64 gone = m_rows.at(i).pid;
			m_rows.removeAt(i);
			m_rowByPid.remove(gone);
			//? Reindex rows after the removed one
			for (int j = i; j < m_rows.size(); ++j)
				m_rowByPid[m_rows.at(j).pid] = j;
			endRemoveRows();
		}
	}

	//? Insertions and updates
	for (int ni = 0; ni < snapshot.rows.size(); ++ni) {
		const auto& incoming = snapshot.rows.at(ni);
		const int oldRow = m_rowByPid.value(incoming.pid, -1);
		if (oldRow == -1) {
			//? Insert new pid in scan order (proxy owns presentation order)
			const int insertAt = m_rows.size();
			beginInsertRows(QModelIndex(), insertAt, insertAt);
			m_rows.append(incoming);
			m_rowByPid.insert(incoming.pid, insertAt);
			endInsertRows();
		} else {
			const auto& current = m_rows.at(oldRow);
			if (current.startTicks != incoming.startTicks or current.name != incoming.name or current.cmd != incoming.cmd
				or current.user != incoming.user or current.memBytes != incoming.memBytes
				or qFuzzyCompare(current.cpuPct, incoming.cpuPct) == false
				or current.threads != incoming.threads or current.state != incoming.state
				or current.ppid != incoming.ppid or current.nice != incoming.nice
				or qFuzzyCompare(current.ioReadRate, incoming.ioReadRate) == false
				or qFuzzyCompare(current.ioWriteRate, incoming.ioWriteRate) == false
				or current.ioKnown != incoming.ioKnown or current.category != incoming.category
				or qFuzzyCompare(current.gpuPct, incoming.gpuPct) == false) {
				m_rows[oldRow] = incoming;
				const int cols = columnCount({});
				const QModelIndex tl = index(oldRow, 0);
				const QModelIndex br = index(oldRow, cols - 1);
				emit dataChanged(tl, br);
			}
		}
	}

	if (m_numpids != snapshot.numpids or m_totalProcs != snapshot.totalProcs
		or m_threadsTotal != snapshot.threadsTotal) {
		m_numpids = snapshot.numpids;
		m_totalProcs = snapshot.totalProcs;
		m_threadsTotal = snapshot.threadsTotal;
		emit totalsChanged();
	}

	//? GPU column appears only when a backend produced valid per-pid data (phase 5)
	double topPct = -1.0;
	for (const auto& r : m_rows)
		if (r.gpuPct >= 0.0)
			topPct = std::max(topPct, r.gpuPct);
	const bool visible = topPct >= 0.0;
	if (visible != m_gpuColumnVisible) {
		if (visible)
			beginInsertColumns(QModelIndex(), GpuCol, GpuCol);
		else
			beginRemoveColumns(QModelIndex(), GpuCol, GpuCol);
		m_gpuColumnVisible = visible;
		if (visible)
			endInsertColumns();
		else
			endRemoveColumns();
		emit gpuColumnChanged();
	}
}

void ProcessModel::detailUpdated(const ProcDetailSnapshot& detail) {
	if (!liveRow(m_selectedIdentity) || detail.pid != selectedPid()
		|| detail.startTicks != m_selectedIdentity.startTicks || detail.generation != m_selectionGeneration) return;
	m_detail = detail;
	emit detailChanged();
}

void ProcessModel::openFilesUpdated(const OpenFilesSnapshot& openFiles) {
	if (!liveRow(m_selectedIdentity) || openFiles.pid != selectedPid()
		|| openFiles.startTicks != m_selectedIdentity.startTicks || openFiles.generation != m_openFilesGeneration)
		return;
	m_openFiles = openFiles;
	emit openFilesChanged();
}

ProcessActions::Target ProcessModel::actionTarget(const QString& token, const QString& capturedName) const {
	const auto identity = Proc::parseIdentity(token.toStdString());
	const int index = identity ? m_rowByPid.value(identity->pid, -1) : -1;
	const auto* row = index >= 0 && rowIdentity(m_rows.at(index)) == *identity ? &m_rows.at(index) : nullptr;
	return {token, identity ? quint64(identity->pid) : 0,
		!capturedName.isEmpty() ? capturedName : (row ? row->name : QString{}),
		row && Proc::isLiveState(row->state)};
}

ProcessActions::Target ProcessModel::actionTargetForPid(quint64 pid) const {
	const int row = m_rowByPid.value(pid, -1);
	if (row < 0) return {{}, pid, QString::number(pid), false};
	return actionTarget(QString::fromStdString(Proc::identityToken(rowIdentity(m_rows.at(row)))));
}

bool ProcessModel::endProcess(const QString& identity, const QString& capturedName) {
	return m_actions.beginEnd(actionTarget(identity, capturedName));
}

bool ProcessModel::reniceIdentity(const QString& identity, int priority) {
	return m_actions.renice(actionTarget(identity), priority);
}

bool ProcessModel::killProcess(quint64 pid, int signal) {
	return m_actions.sendSignal(actionTargetForPid(pid), signal);
}

bool ProcessModel::renice(quint64 pid, int priority) {
	return m_actions.renice(actionTargetForPid(pid), priority);
}

void ProcessModel::requestOpenFiles(quint64 pid) {
	const int row = m_rowByPid.value(pid, -1);
	if (row < 0) return;
	const auto identity = rowIdentity(m_rows.at(row));
	if (!liveRow(identity)) return;
	if (identity != m_selectedIdentity) {
		// Compatibility calls may read another represented row, but never replace selected files.
		TopEngine::requestOpenFiles(identity, 0);
		return;
	}
	if (m_openFiles.valid || !m_openFiles.files.isEmpty() || !m_openFiles.error.isEmpty()) {
		m_openFiles = {};
		emit openFilesChanged();
	}
	TopEngine::requestOpenFiles(identity, ++m_openFilesGeneration);
}
