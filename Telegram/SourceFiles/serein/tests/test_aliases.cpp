#include "serein/privacy/alias_rules.h"
#include "serein/privacy/alias_sync_codec.h"
#include "serein/schema/gen/config/aliases.h"
#include "serein/tests/require.h"

#include <doctest/doctest.h>

TEST_CASE("Aliases") {
	using namespace Serein::Privacy;
	const auto parsed = ParsePeerAliasesConfig(
		R"({"version":1,"names":{"777000":"Service","42":"Friend"}})");
	Require(parsed && parsed->names.size() == 2
		&& parsed->names.at(QString::fromLatin1("42")) == QString::fromLatin1("Friend"),
		"alias config not parsed");
	Require(ParsePeerAliasesConfig(SerializePeerAliasesConfig(*parsed)) == parsed,
		"alias config does not round trip");
	for (const auto bad : {
		R"({"version":2,"names":{}})",
		R"({"version":1})",
		R"({"version":1,"names":{},"extra":1})",
		R"({"version":1,"names":{"0":"Zero"}})",
		R"({"version":1,"names":{"042":"Padded"}})",
		R"({"version":1,"names":{"42":""}})",
		R"({"version":1,"names":{"42":" padded"}})",
		R"({"version":1,"names":{"42":"line\nbreak"}})",
	}) {
		Require(!ParsePeerAliasesConfig(bad), "malformed alias config accepted");
	}
	auto many = PeerAliasesConfig();
	for (auto i = 1; i <= 1001; ++i) {
		many.names.emplace(QString::number(i), QString::fromLatin1("Name"));
	}
	Require(!ParsePeerAliasesConfig(SerializePeerAliasesConfig(many)),
		"too many aliases accepted");
	Require(ValidAlias(QString::fromUtf8("\u5C0F\u660E"))
		&& !ValidAlias(QString(97, QChar(u'a'))),
		"alias length rules");
}

TEST_CASE("Alias sync codec") {
	using namespace Serein::Privacy;
	const auto raw = QByteArray(
		R"({"nkmrcfg":{"chatNameOverride_1698211254":"Epic Games","userNameOverride_42":"Alice","other":true,"chatNameOverride_0":"bad"}})");
	const auto parsed = ParseNekoSettingsJson(raw);
	Require(parsed.has_value(), "neko settings json not parsed");
	Require(parsed->chats.size() == 1
		&& parsed->chats.at(1698211254ULL) == QString::fromLatin1("Epic Games"),
		"chat override not extracted");
	Require(parsed->users.size() == 1
		&& parsed->users.at(42ULL) == QString::fromLatin1("Alice"),
		"user override not extracted");

	const auto chatKey = MakePatchKey(false, 1698211254ULL);
	const auto userKey = MakePatchKey(true, 42ULL);
	Require(chatKey == QString::fromLatin1("xfrmk_p_c_1698211254")
		&& userKey == QString::fromLatin1("xfrmk_p_u_42"),
		"patch key format mismatch");

	const auto editVal = QString::fromUtf8(
		SerializePatchValue(QString::fromLatin1("New Epic"), 2000));
	const auto delVal = QString::fromUtf8(
		SerializePatchValue(QString(), 2000));
	const auto staleVal = QString::fromUtf8(
		SerializePatchValue(QString::fromLatin1("Stale"), 500));

	const auto editPatch = ParsePatchEntry(chatKey, editVal);
	const auto delPatch = ParsePatchEntry(userKey, delVal);
	const auto stalePatch = ParsePatchEntry(
		QString::fromLatin1("xfrmk_p_1698211254"), staleVal);
	Require(editPatch && !editPatch->isUser && editPatch->bareId == 1698211254ULL
		&& editPatch->name == QString::fromLatin1("New Epic"),
		"edit patch parse failed");
	Require(delPatch && delPatch->isUser && delPatch->name.isEmpty(),
		"delete patch parse failed");
	Require(stalePatch && !stalePatch->isUser && stalePatch->timestampMs == 500,
		"legacy patch parse failed");

	auto merged = *parsed;
	ApplyPatchesToSnapshot(merged, { *stalePatch }, 1000);
	Require(merged.chats.at(1698211254ULL) == QString::fromLatin1("Epic Games"),
		"stale patch should not overwrite newer cloud state");
	ApplyPatchesToSnapshot(merged, { *editPatch, *delPatch }, 1000);
	Require(merged.chats.at(1698211254ULL) == QString::fromLatin1("New Epic"),
		"newer edit patch not applied");
	Require(merged.users.empty(),
		"newer delete patch did not remove user override");

	const auto utf8Raw = QByteArray(
		"{\"nkmrcfg\":{\"chatNameOverride_3833310085\":\"\xF0\x9F\x94\x8D\xE9\xA2\x91\xE9\x81\x93(1)\"}}");
	const auto utf8Parsed = ParseNekoSettingsJson(utf8Raw);
	Require(utf8Parsed && utf8Parsed->chats.size() == 1
		&& utf8Parsed->chats.contains(3833310085ULL),
		"large bare id with unicode/emoji failed");
	auto cfg = PeerAliasesConfig();
	cfg.names.emplace(
		QString::number((quint64(0x82ULL) << 48) | 3833310085ULL),
		utf8Parsed->chats.at(3833310085ULL));
	Require(ParsePeerAliasesConfig(SerializePeerAliasesConfig(cfg)) == cfg,
		"serialized channel alias config failed round trip");
}
