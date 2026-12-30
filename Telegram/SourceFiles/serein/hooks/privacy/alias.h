#pragma once

#include "base/basic_types.h"

#include <QtGui/QColor>

#include <memory>
#include <optional>

class PeerData;
namespace Main { class SessionShow; }

namespace Serein::Privacy {

[[nodiscard]] const QString &Alias(not_null<const PeerData*> peer);
[[nodiscard]] const QString &DisplayName(not_null<const PeerData*> peer);
[[nodiscard]] std::optional<QColor> AliasTitleColor(
	not_null<const PeerData*> peer,
	const QColor &baseColor);
void ShowAlias(std::shared_ptr<Main::SessionShow> show, not_null<PeerData*> peer);

} // namespace Serein::Privacy
