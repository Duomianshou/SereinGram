#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include <map>
#include <optional>
#include <vector>

namespace Serein::Privacy {

struct CloudRemarkPatch {
	bool isUser = false;
	quint64 bareId = 0;
	QString name;
	qint64 timestampMs = 0;
};

struct CloudRemarksSnapshot {
	std::map<quint64, QString> chats;
	std::map<quint64, QString> users;
};

[[nodiscard]] std::optional<CloudRemarksSnapshot> ParseNekoSettingsJson(
	const QByteArray &json);
[[nodiscard]] QString MakePatchKey(bool isUser, quint64 bareId);
[[nodiscard]] QByteArray SerializePatchValue(
	const QString &name,
	qint64 timestampMs);
[[nodiscard]] std::optional<CloudRemarkPatch> ParsePatchEntry(
	const QString &key,
	const QString &value);
void ApplyPatchesToSnapshot(
	CloudRemarksSnapshot &snapshot,
	const std::vector<CloudRemarkPatch> &patches,
	qint64 cloudUpdatedAtMs);

} // namespace Serein::Privacy
