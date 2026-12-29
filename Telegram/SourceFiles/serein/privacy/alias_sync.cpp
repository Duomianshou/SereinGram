#include "serein/privacy/alias_sync.h"

#include "serein/core/options.h"
#include "serein/core/session_lifetime.h"
#include "serein/privacy/alias.h"
#include "serein/privacy/alias_sync_codec.h"
#include "serein/privacy/options.h"
#include "apiwrap.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_account.h"
#include "main/main_session.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QStringList>
#include <QtCore/QTimer>

#include <zlib.h>

#include <algorithm>
#include <map>
#include <memory>
#include <vector>

namespace Serein::Privacy {
namespace {

constexpr auto kCloudBotId = UserId(1433866570ULL);
constexpr auto kCloudBotUsername = "NextAloneBot";
constexpr auto kInitialSyncDelayMs = 2500;
constexpr auto kPollIntervalMs = 60 * 1000;
constexpr auto kChunkBatchSize = 50;
constexpr auto kMaxChunks = 512;
constexpr auto kMaxInflatedBytes = qsizetype(16 * 1024 * 1024);

struct ZlibGuard {
	z_stream &stream;

	~ZlibGuard() {
		inflateEnd(&stream);
	}
};

[[nodiscard]] std::optional<QByteArray> InflateGzip(
		const QByteArray &compressed) {
	if (compressed.isEmpty()) {
		return std::nullopt;
	}
	auto stream = z_stream();
	if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK) {
		return std::nullopt;
	}
	const auto guard = ZlibGuard{ stream };
	stream.next_in = reinterpret_cast<Bytef*>(
		const_cast<char*>(compressed.constData()));
	stream.avail_in = static_cast<uInt>(compressed.size());
	auto output = QByteArray();
	auto buffer = QByteArray(16384, Qt::Uninitialized);
	while (true) {
		stream.next_out = reinterpret_cast<Bytef*>(buffer.data());
		stream.avail_out = static_cast<uInt>(buffer.size());
		const auto status = inflate(&stream, Z_NO_FLUSH);
		if (status != Z_OK && status != Z_STREAM_END) {
			return std::nullopt;
		}
		const auto produced = static_cast<qsizetype>(buffer.size())
			- static_cast<qsizetype>(stream.avail_out);
		if (produced > 0) {
			if (output.size() + produced > kMaxInflatedBytes) {
				return std::nullopt;
			}
			output.append(buffer.constData(), produced);
		}
		if (status == Z_STREAM_END) {
			return output;
		}
		if (stream.avail_in == 0 && produced == 0) {
			return std::nullopt;
		}
	}
}

[[nodiscard]] std::optional<QString> ExtractStringValue(
		const QJsonObject &object,
		const QString &key) {
	const auto value = object.value(key);
	return value.isString() ? std::make_optional(value.toString()) : std::nullopt;
}

class SyncWorker final : public QObject {
public:
	explicit SyncWorker(not_null<Main::Session*> session)
	: _session(session) {
		connect(&_timer, &QTimer::timeout, this, [=] {
			_timer.setInterval(kPollIntervalMs);
			triggerSync();
		});
		_timer.start(kInitialSyncDelayMs);
		ForDevice().Value(
			kLocalNames
		) | rpl::skip(1) | rpl::on_next([=](bool enabled) {
			if (enabled) {
				triggerSync();
			}
		}, _lifetime);
	}

	void onLocalAliasEdited(not_null<PeerData*> peer, const QString &value) {
		auto isUser = false;
		auto bareId = quint64(0);
		if (peerIsChannel(peer->id)) {
			bareId = peerToChannel(peer->id).bare;
		} else if (peerIsChat(peer->id)) {
			bareId = peerToChat(peer->id).bare;
		} else if (peerIsUser(peer->id)) {
			isUser = true;
			bareId = peerToUser(peer->id).bare;
		} else {
			return;
		}
		const auto ts = QDateTime::currentMSecsSinceEpoch();
		const auto key = MakePatchKey(isUser, bareId);
		const auto payload = QString::fromUtf8(SerializePatchValue(value, ts));
		_pendingUploads[key] = CloudRemarkPatch{
			.isUser = isUser,
			.bareId = bareId,
			.name = value,
			.timestampMs = ts,
		};
		uploadPatch(key, payload, ts);
	}

	rpl::lifetime &lifetime() {
		return _lifetime;
	}

private:
	void resolveBot(Fn<void(UserData*)> done) {
		if (const auto user = _session->data().userLoaded(kCloudBotId)) {
			done(user);
			return;
		}
		const auto username = QString::fromLatin1(kCloudBotUsername);
		if (const auto peer = _session->data().peerByUsername(username)) {
			if (const auto user = peer->asUser()) {
				done(user);
				return;
			}
		}
		const auto guard = QPointer<SyncWorker>(this);
		_session->api().request(MTPcontacts_ResolveUsername(
			MTP_flags(0),
			MTP_string(username),
			MTP_string(QString())
		)).done([=](const MTPcontacts_ResolvedPeer &result) {
			if (!guard) {
				return;
			}
			const auto &data = result.data();
			_session->data().processUsers(data.vusers());
			_session->data().processChats(data.vchats());
			const auto peer = _session->data().peerLoaded(
				peerFromMTP(data.vpeer()));
			done(peer ? peer->asUser() : nullptr);
		}).fail([=] {
			if (guard) {
				done(nullptr);
			}
		}).send();
	}

	void invokeStorage(
			not_null<UserData*> bot,
			const QString &method,
			const QByteArray &paramsJson,
			Fn<void(std::optional<QByteArray>)> done) {
		const auto guard = QPointer<SyncWorker>(this);
		_session->api().request(MTPbots_InvokeWebViewCustomMethod(
			bot->inputUser(),
			MTP_string(method),
			MTP_dataJSON(MTP_bytes(paramsJson))
		)).done([=](const MTPDataJSON &result) {
			if (guard) {
				done(result.data().vdata().v);
			}
		}).fail([=](const MTP::Error &) {
			if (guard) {
				done(std::nullopt);
			}
		}).send();
	}

	void uploadPatch(const QString &key, const QString &value, qint64 ts) {
		const auto guard = QPointer<SyncWorker>(this);
		resolveBot([=](UserData *bot) {
			if (!guard || !bot) {
				return;
			}
			auto obj = QJsonObject();
			obj.insert(QString::fromLatin1("key"), key);
			obj.insert(QString::fromLatin1("value"), value);
			const auto params = QJsonDocument(obj).toJson(
				QJsonDocument::Compact);
			invokeStorage(
				bot,
				QString::fromLatin1("saveStorageValue"),
				params,
				[=](std::optional<QByteArray> response) {
					if (!guard || !response) {
						return;
					}
					const auto i = _pendingUploads.find(key);
					if (i != _pendingUploads.end()
						&& i->second.timestampMs == ts) {
						_pendingUploads.erase(i);
					}
					_lastPatchFingerprint.clear();
				});
		});
	}

	void flushPendingUploads() {
		for (const auto &[key, patch] : _pendingUploads) {
			const auto payload = QString::fromUtf8(
				SerializePatchValue(patch.name, patch.timestampMs));
			uploadPatch(key, payload, patch.timestampMs);
		}
	}

	void triggerSync() {
		if (_inFlight) {
			return;
		}
		_inFlight = true;
		flushPendingUploads();
		const auto guard = QPointer<SyncWorker>(this);
		resolveBot([=](UserData *bot) {
			if (!guard) {
				return;
			}
			if (!bot) {
				_inFlight = false;
				return;
			}
			fetchStorageKeys(bot);
		});
	}

	void fetchStorageKeys(not_null<UserData*> bot) {
		const auto guard = QPointer<SyncWorker>(this);
		invokeStorage(
			bot,
			QString::fromLatin1("getStorageKeys"),
			QByteArrayLiteral("{}"),
			[=](std::optional<QByteArray> raw) {
				if (!guard) {
					return;
				}
				if (!raw) {
					_inFlight = false;
					return;
				}
				const auto doc = QJsonDocument::fromJson(*raw);
				if (!doc.isArray()) {
					_inFlight = false;
					return;
				}
				auto patchKeys = QStringList();
				const auto patchPrefix = QString::fromLatin1("xfrmk_p_");
				for (const auto &entry : doc.array()) {
					const auto key = entry.toString();
					if (key.startsWith(patchPrefix)) {
						patchKeys.push_back(key);
					}
				}
				std::sort(patchKeys.begin(), patchKeys.end());
				fetchMetaAndPatches(bot, std::move(patchKeys));
			});
	}

	void fetchMetaAndPatches(not_null<UserData*> bot, QStringList patchKeys) {
		auto keysArray = QJsonArray();
		const auto kCount = QString::fromLatin1("neko_settings");
		const auto kEncoding = QString::fromLatin1("neko_settings_encoding");
		const auto kUpdatedAt = QString::fromLatin1("neko_settings_updated_at");
		keysArray.append(kCount);
		keysArray.append(kEncoding);
		keysArray.append(kUpdatedAt);
		for (const auto &key : patchKeys) {
			keysArray.append(key);
		}
		auto obj = QJsonObject();
		obj.insert(QString::fromLatin1("keys"), keysArray);
		const auto params = QJsonDocument(obj).toJson(QJsonDocument::Compact);
		const auto guard = QPointer<SyncWorker>(this);
		invokeStorage(
			bot,
			QString::fromLatin1("getStorageValues"),
			params,
			[=](std::optional<QByteArray> raw) {
				if (!guard) {
					return;
				}
				if (!raw) {
					_inFlight = false;
					return;
				}
				const auto doc = QJsonDocument::fromJson(*raw);
				if (!doc.isObject()) {
					_inFlight = false;
					return;
				}
				const auto values = doc.object();
				const auto countStr = ExtractStringValue(
					values, kCount).value_or(QString());
				const auto encoding = ExtractStringValue(
					values, kEncoding).value_or(QString());
				const auto updatedAtStr = ExtractStringValue(
					values, kUpdatedAt).value_or(QString());
				auto okTs = false;
				const auto updatedAt = updatedAtStr.toLongLong(&okTs);
				const auto cloudUpdatedAtMs = okTs ? updatedAt : qint64(0);
				auto patches = std::vector<CloudRemarkPatch>();
				auto fingerprint = QString();
				for (const auto &key : patchKeys) {
					const auto val = ExtractStringValue(values, key);
					if (!val) {
						continue;
					}
					fingerprint += key + QLatin1Char('=') + *val + QLatin1Char('\n');
					if (auto parsed = ParsePatchEntry(key, *val)) {
						patches.push_back(std::move(*parsed));
					}
				}
				auto okCount = false;
				const auto numChunks = countStr.toInt(&okCount);
				const auto needChunks = okCount
					&& numChunks > 0
					&& numChunks <= kMaxChunks
					&& (!_hasBaseSnapshot || cloudUpdatedAtMs != _lastUpdatedAtMs);
				if (!needChunks) {
					if (!_hasBaseSnapshot && (!okCount || numChunks <= 0)) {
						_inFlight = false;
						return;
					}
					if (_hasSyncedOnce && fingerprint == _lastPatchFingerprint) {
						_inFlight = false;
						return;
					}
					_lastPatchFingerprint = std::move(fingerprint);
					applyMerged(patches, cloudUpdatedAtMs);
					_inFlight = false;
					return;
				}
				auto collected = std::make_shared<QStringList>();
				collected->reserve(numChunks);
				fetchChunks(
					bot,
					numChunks,
					0,
					encoding,
					cloudUpdatedAtMs,
					std::move(patches),
					std::move(fingerprint),
					std::move(collected));
			});
	}

	void fetchChunks(
			not_null<UserData*> bot,
			int numChunks,
			int offset,
			QString encoding,
			qint64 cloudUpdatedAtMs,
			std::vector<CloudRemarkPatch> patches,
			QString fingerprint,
			std::shared_ptr<QStringList> collected) {
		if (offset >= numChunks) {
			const auto payload = collected->join(QString());
			auto rawJson = QByteArray();
			if (encoding == QString::fromLatin1("gzip_base64_v1")) {
				const auto compressed = QByteArray::fromBase64(payload.toLatin1());
				const auto inflated = InflateGzip(compressed);
				if (!inflated) {
					_inFlight = false;
					return;
				}
				rawJson = *inflated;
			} else {
				rawJson = payload.toUtf8();
			}
			const auto parsed = ParseNekoSettingsJson(rawJson);
			if (!parsed) {
				_inFlight = false;
				return;
			}
			_baseSnapshot = *parsed;
			_hasBaseSnapshot = true;
			_lastUpdatedAtMs = cloudUpdatedAtMs;
			_lastPatchFingerprint = std::move(fingerprint);
			applyMerged(patches, cloudUpdatedAtMs);
			_inFlight = false;
			return;
		}
		const auto end = std::min(offset + kChunkBatchSize, numChunks);
		auto keysArray = QJsonArray();
		const auto prefix = QString::fromLatin1("neko_settings_");
		for (auto i = offset; i < end; ++i) {
			keysArray.append(prefix + QString::number(i));
		}
		auto obj = QJsonObject();
		obj.insert(QString::fromLatin1("keys"), keysArray);
		const auto params = QJsonDocument(obj).toJson(QJsonDocument::Compact);
		const auto guard = QPointer<SyncWorker>(this);
		invokeStorage(
			bot,
			QString::fromLatin1("getStorageValues"),
			params,
			[=](std::optional<QByteArray> raw) mutable {
				if (!guard) {
					return;
				}
				if (!raw) {
					_inFlight = false;
					return;
				}
				const auto doc = QJsonDocument::fromJson(*raw);
				if (!doc.isObject()) {
					_inFlight = false;
					return;
				}
				const auto values = doc.object();
				for (auto i = offset; i < end; ++i) {
					const auto chunk = ExtractStringValue(
						values, prefix + QString::number(i));
					if (!chunk) {
						_inFlight = false;
						return;
					}
					collected->push_back(*chunk);
				}
				fetchChunks(
					bot,
					numChunks,
					end,
					std::move(encoding),
					cloudUpdatedAtMs,
					std::move(patches),
					std::move(fingerprint),
					std::move(collected));
			});
	}

	void applyMerged(
			const std::vector<CloudRemarkPatch> &remotePatches,
			qint64 cloudUpdatedAtMs) {
		auto merged = _baseSnapshot;
		ApplyPatchesToSnapshot(merged, remotePatches, cloudUpdatedAtMs);
		auto localPending = std::vector<CloudRemarkPatch>();
		localPending.reserve(_pendingUploads.size());
		for (const auto &entry : _pendingUploads) {
			localPending.push_back(entry.second);
		}
		ApplyPatchesToSnapshot(merged, localPending, cloudUpdatedAtMs);
		auto aliases = PeerAliases();
		for (const auto &[bareId, name] : merged.chats) {
			const auto chatId = ChatId(bareId);
			const auto peerId = _session->data().chatLoaded(chatId)
				? peerFromChat(chatId)
				: peerFromChannel(ChannelId(bareId));
			aliases[peerId] = name;
		}
		for (const auto &[bareId, name] : merged.users) {
			aliases[peerFromUser(UserId(bareId))] = name;
		}
		const auto autoEnable = !_hasSyncedOnce;
		_hasSyncedOnce = true;
		ApplySyncedAliases(_session, aliases, autoEnable);
	}

	not_null<Main::Session*> _session;
	QTimer _timer;
	rpl::lifetime _lifetime;
	bool _inFlight = false;
	bool _hasBaseSnapshot = false;
	bool _hasSyncedOnce = false;
	qint64 _lastUpdatedAtMs = 0;
	QString _lastPatchFingerprint;
	CloudRemarksSnapshot _baseSnapshot;
	std::map<QString, CloudRemarkPatch> _pendingUploads;

};

auto &Workers() {
	static auto workers = std::map<Main::Session*, std::unique_ptr<SyncWorker>>();
	return workers;
}

} // namespace

void StartAliasSync(gsl::not_null<Main::Session*> session) {
	auto &workers = Workers();
	if (workers.contains(session)) {
		return;
	}
	auto worker = std::make_unique<SyncWorker>(session);
	const auto inserted = workers.emplace(session, std::move(worker)).first;
	details::BindSessionCleanup(
		session,
		session->account().sessionValue(),
		[session] { Workers().erase(session); },
		inserted->second->lifetime());
}

void NotifyLocalAliasEdited(
		gsl::not_null<PeerData*> peer,
		const QString &value) {
	auto &workers = Workers();
	if (const auto i = workers.find(&peer->session()); i != workers.end()) {
		i->second->onLocalAliasEdited(peer, value);
	}
}

} // namespace Serein::Privacy
