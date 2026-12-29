#pragma once

#include <gsl/pointers>

class PeerData;
class QString;

namespace Main {
class Session;
} // namespace Main

namespace Serein::Privacy {

void StartAliasSync(gsl::not_null<Main::Session*> session);
void NotifyLocalAliasEdited(
	gsl::not_null<PeerData*> peer,
	const QString &value);

} // namespace Serein::Privacy
