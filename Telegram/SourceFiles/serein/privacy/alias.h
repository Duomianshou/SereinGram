#pragma once

#include "base/basic_types.h"
#include "serein/core/options.h"
#include "serein/hooks/privacy/alias.h"
#include "serein/privacy/alias_rules.h"

namespace Main {
class Session;
} // namespace Main

namespace Serein::Privacy {

using PeerAliases = base::flat_map<PeerId, QString>;

[[nodiscard]] std::optional<PeerAliases> ParseAliases(const QByteArray &raw);
[[nodiscard]] QByteArray SerializeAliases(const PeerAliases &aliases);
[[nodiscard]] QString SetAlias(
	not_null<PeerData*> peer,
	const QString &value,
	const QString &expected);
[[nodiscard]] int ApplySyncedAliases(
	not_null<Main::Session*> session,
	const PeerAliases &aliases,
	bool autoEnableIfDisabled);

inline const auto kAliases = Option<QByteArray>{
	"serein.peerAliases", Scope::Account, QByteArray(),
	Category::Privacy, "lng_serein_peer_alias", 0,
	[](const QByteArray &raw) { return ParseAliases(raw).has_value(); } };

inline constexpr auto kLocalNamesTint = Option<bool>{
	"serein.localNamesTint", Scope::Device, true,
	Category::Privacy, "lng_serein_local_names",
	static_cast<unsigned>(Flag::RefreshDialogList) };

inline void RegisterAliasOptions(Registry &registry) {
	Expects(registry.Add(kAliases));
	Expects(registry.Add(kLocalNamesTint));
}

} // namespace Serein::Privacy
