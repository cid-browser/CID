#pragma once

#include <QJsonValue>
#include <QList>
#include <QString>

#include <functional>

// Saved passwords. They live in Chromium's own password manager, the same one Brave has: it
// offers to save them when signing in and fills them in, and its CSV files (name,url,
// username,password,note) import and export as Brave's do. CID shows them in its own page
// (cid:contrasenas): it reads and changes them through that manager's page, loaded in a
// browser no one sees, and never shows Chromium's. Chrome style only: in the light Alloy
// style Chromium has no password manager.
namespace Passwords {

bool available(); // in this session

// "Offer to save passwords" (Chromium's credentials_enable_service), in the normal
// profile; incognito windows follow it. On unless turned off.
bool offerToSave();
void setOfferToSave(bool on);

// Every call answers once, later, with its result or an error message.
using Done = std::function<void(const QJsonValue &result, const QString &error)>;

void list(Done done);                // [{id, site, url, username}], by site
void reveal(int id, Done done);      // {password, note}
void add(const QString &url, const QString &username, const QString &password, const QString &note, Done done);
void change(int id, const QString &username, const QString &password, const QString &note, Done done);
void remove(int id, Done done);

// Whether path looks like a passwords CSV (a header with a password column).
bool isPasswordsCsv(const QString &path);
// Imports a CSV with Chromium's importer: {status, imported, entries: [{id, url, username,
// status}]}. With status "CONFLICTS" nothing is imported yet: entries are the passwords
// already saved with another value, and continueImport() says which of them to replace.
void importFile(const QString &path, Done done);
void continueImport(const QList<int> &replace, Done done);
// Writes every password to path in Brave and Chrome's CSV format: {count}.
void exportTo(const QString &path, Done done);

void shutdown(); // before the profile and Chromium

} // namespace Passwords
