#include "serein/privacy/alias_sync_codec.h"

#include "serein/privacy/alias_rules.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonParseError>

namespace Serein::Privacy {
namespace {

constexpr auto kChatOverridePrefix = "chatNameOverride_";
constexpr auto kUserOverridePrefix = "userNameOverride_";
constexpr auto kPatchChatPrefix = "xfrmk_p_c_";
constexpr auto kPatchUserPrefix = "xfrmk_p_u_";
constexpr auto kPatchLegacyPrefix = "xfrmk_p_";

[[nodiscard]] std::optional<quint64> ParseBareId(const QString &text) {
	if (text.isEmpty() || text.startsWith(QLatin1Char('0'))) {
		return std::nullopt;
	}
	auto ok = false;
	const auto id = text.toULongLong(&ok);
	if (!ok || !id || QString::number(id) != text) {
		return std::nullopt;
	}
	return id;
}

[[nodiscard]] QString NormalizeAlias(const QString &raw) {
	auto clean = raw.trimmed();
	clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
	clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
	if (clean.size() > 96) {
		clean.truncate(96);
		clean = clean.trimmed();
	}
	return ValidAlias(clean) ? clean : QString();
}

} // namespace

std::optional<CloudRemarksSnapshot> ParseNekoSettingsJson(
		const QByteArray &json) {
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(json, &error);
	if (error.error != QJsonParseError::NoError || !document.isObject()) {
		return std::nullopt;
	}
	const auto root = document.object();
	const auto cfgValue = root.value(QString::fromLatin1("nkmrcfg"));
	if (!cfgValue.isObject()) {
		return std::nullopt;
	}
	const auto cfg = cfgValue.toObject();
	const auto chatPrefix = QString::fromLatin1(kChatOverridePrefix);
	const auto userPrefix = QString::fromLatin1(kUserOverridePrefix);
	auto snapshot = CloudRemarksSnapshot();
	for (auto i = cfg.constBegin(); i != cfg.constEnd(); ++i) {
		if (!i.value().isString()) {
			continue;
		}
		const auto key = i.key();
		if (key.startsWith(chatPrefix)) {
			const auto id = ParseBareId(key.mid(chatPrefix.size()));
			const auto name = NormalizeAlias(i.value().toString());
			if (id && !name.isEmpty()) {
				snapshot.chats[*id] = name;
			}
		} else if (key.startsWith(userPrefix)) {
			const auto id = ParseBareId(key.mid(userPrefix.size()));
			const auto name = NormalizeAlias(i.value().toString());
			if (id && !name.isEmpty()) {
				snapshot.users[*id] = name;
			}
		}
	}
	return snapshot;
}

QString MakePatchKey(bool isUser, quint64 bareId) {
	return QString::fromLatin1(isUser ? kPatchUserPrefix : kPatchChatPrefix)
		+ QString::number(bareId);
}

QByteArray SerializePatchValue(const QString &name, qint64 timestampMs) {
	auto object = QJsonObject();
	object.insert(QString::fromLatin1("name"), name);
	object.insert(QString::fromLatin1("ts"), static_cast<double>(timestampMs));
	return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

std::optional<CloudRemarkPatch> ParsePatchEntry(
		const QString &key,
		const QString &value) {
	const auto chatPrefix = QString::fromLatin1(kPatchChatPrefix);
	const auto userPrefix = QString::fromLatin1(kPatchUserPrefix);
	const auto legacyPrefix = QString::fromLatin1(kPatchLegacyPrefix);
	auto isUser = false;
	auto idPart = QString();
	if (key.startsWith(userPrefix)) {
		isUser = true;
		idPart = key.mid(userPrefix.size());
	} else if (key.startsWith(chatPrefix)) {
		idPart = key.mid(chatPrefix.size());
	} else if (key.startsWith(legacyPrefix)) {
		idPart = key.mid(legacyPrefix.size());
	} else {
		return std::nullopt;
	}
	const auto bareId = ParseBareId(idPart);
	if (!bareId) {
		return std::nullopt;
	}
	auto error = QJsonParseError();
	const auto document = QJsonDocument::fromJson(value.toUtf8(), &error);
	if (error.error != QJsonParseError::NoError || !document.isObject()) {
		return std::nullopt;
	}
	const auto object = document.object();
	const auto nameValue = object.value(QString::fromLatin1("name"));
	const auto tsValue = object.value(QString::fromLatin1("ts"));
	if (!nameValue.isString() || !tsValue.isDouble()) {
		return std::nullopt;
	}
	const auto rawName = nameValue.toString();
	auto cleanName = QString();
	if (!rawName.isEmpty()) {
		cleanName = NormalizeAlias(rawName);
		if (cleanName.isEmpty()) {
			return std::nullopt;
		}
	}
	const auto ts = static_cast<qint64>(tsValue.toDouble());
	if (ts < 0) {
		return std::nullopt;
	}
	return CloudRemarkPatch{
		.isUser = isUser,
		.bareId = *bareId,
		.name = std::move(cleanName),
		.timestampMs = ts,
	};
}

void ApplyPatchesToSnapshot(
		CloudRemarksSnapshot &snapshot,
		const std::vector<CloudRemarkPatch> &patches,
		qint64 cloudUpdatedAtMs) {
	for (const auto &patch : patches) {
		if (cloudUpdatedAtMs > 0 && patch.timestampMs < cloudUpdatedAtMs) {
			continue;
		}
		auto &target = patch.isUser ? snapshot.users : snapshot.chats;
		if (patch.name.isEmpty()) {
			target.erase(patch.bareId);
		} else {
			target[patch.bareId] = patch.name;
		}
	}
}

} // namespace Serein::Privacy
