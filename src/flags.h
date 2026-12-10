#pragma once

#include <QIcon>
#include <QString>

// Country flags, drawn by CID (flag emoji don't show on Windows, nor on desktops without a
// colour emoji font). Simplified so they read well at menu size. An empty or unknown code
// gives a globe line icon.
namespace Flags {

QIcon icon(const QString &countryCode);
bool has(const QString &countryCode);

} // namespace Flags
