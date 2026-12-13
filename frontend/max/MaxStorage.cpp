// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxStorage.hpp"
#include <OBSApp.hpp>
#include <util/config-file.h>
#include <util/util.hpp>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <windows.h>

namespace OBSMax::Storage {
namespace {
QString studioConfig;
QString studioModules;
QString rescue;
bool concurrent = false;
#ifdef OBS_MAX_TESTS
bool isolatedTest = false;
#endif
QSet<QString> protectedScenes;
QHash<QString, QByteArray> revisions;
QHash<QString, QString> drafts;
QSet<QString> createdHere;
QSet<QString> ownedProfiles;

bool studioRunning()
{
#ifdef OBS_MAX_TESTS
	if (isolatedTest)
		return QCoreApplication::arguments().contains("--max-test-other-editor");
#endif
	HANDLE handle = OpenMutexW(SYNCHRONIZE, FALSE, L"OBSStudioCore");
	if (!handle)
		return GetLastError() == ERROR_ACCESS_DENIED;
	CloseHandle(handle);
	return true;
}

QByteArray fingerprint(const QString &path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
		return {};
	QCryptographicHash hash(QCryptographicHash::Sha256);
	if (!hash.addData(&file))
		return {};
	return hash.result();
}

bool backup(const QString &path)
{
	// Keep the first pre-MAX version beside the original. Unlike OBS's .bak
	// this snapshot isn't rotated by the next autosave.
	const QString copy = path + ".obsmax-original";
	return QFileInfo(copy).isFile() || QFile::copy(path, copy);
}

QString location(config_t *config, const char *key, const QString &fallback)
{
	QString path = config ? QString::fromUtf8(config_get_string(config, "Locations", key)) : QString();
	if (QDir::isAbsolutePath(path) && QFileInfo(path).isDir())
		return QDir::cleanPath(path);
	return fallback;
}
} // namespace

void connectLibrary(OBSApp &app)
{
	const auto args = QCoreApplication::arguments();
	if (args.contains("--max-isolated") || args.contains("--portable") || args.contains("-p"))
		return;
	const QString home = QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA"));
#ifdef OBS_MAX_TESTS
	if (args.contains("--obs-max-test")) {
		// Test sessions can only use a marked synthetic roaming directory
		// inside their own disposable runtime folder.
		const auto root = QDir(QCoreApplication::applicationDirPath() + "/../../fixture/roaming");
		if (!args.contains("--obs-max-shared-test") || !root.exists("obs-max-test.flag") ||
		    root.canonicalPath() != QDir(home).canonicalPath())
			return;
		isolatedTest = true;
	}
#endif
	if (!QDir::isAbsolutePath(home) || !QDir(home).exists())
		return;
	ConfigFile global;
	const QString path = home + "/obs-studio/global.ini";
	if (QFileInfo(path).isFile())
		global.Open(path.toUtf8().constData(), CONFIG_OPEN_EXISTING);
	auto scenes = location(global, "SceneCollections", home);
	auto profiles = location(global, "Profiles", home);
	app.userScenesLocation = std::filesystem::path(scenes.toStdWString());
	app.userProfilesLocation = std::filesystem::path(profiles.toStdWString());
	studioConfig = location(global, "Configuration", home) + "/obs-studio/user.ini";
	studioModules = location(global, "PluginManagerSettings", home) + "/obs-studio/plugin_manager/modules.json";
	concurrent = studioRunning();
	// A second copy of MAX can live in a different folder. The regular
	// portable-mode lock cannot detect a shared Studio library in this case.
#ifdef OBS_MAX_TESTS
	if (!isolatedTest)
#endif
	{
		struct LibraryLock {
			HANDLE handle = nullptr;
			~LibraryLock() { if (handle) CloseHandle(handle); }
		};
		static LibraryLock owner;
		const auto key = QCryptographicHash::hash((profiles + "\n" + scenes).toLower().toUtf8(),
							 QCryptographicHash::Sha256).toHex();
		const auto name = QString("Local\\OBSMax.Library.%1").arg(QString::fromLatin1(key));
		owner.handle = CreateMutexW(nullptr, FALSE, reinterpret_cast<const wchar_t *>(name.utf16()));
		const bool busy = !owner.handle || GetLastError() == ERROR_ALREADY_EXISTS;
		concurrent = concurrent || busy;
	}
	rescue = QDir::cleanPath(QDir(QString::fromStdWString(app.userConfigLocation.wstring())).absolutePath() +
				"/obs-studio/scene-recovery/" +
				QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-zzz") +
				"-" + QString::number(QCoreApplication::applicationPid()));
	blog(LOG_INFO, "[OBS MAX] Using OBS Studio's profile and collection folders%s",
	     concurrent ? " (another editor is open)" : "");
}

void initialSelection(OBSApp &app)
{
	if (!shared() || !QFileInfo(studioConfig).isFile())
		return;
	ConfigFile studio;
	if (studio.Open(studioConfig.toUtf8().constData(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS)
		return;
	// Only seed the first editor selection. Never copy global state, auth
	// accounts, hotkeys, stream destinations, or the ordinary OBS window.
	auto *local = app.GetUserConfig();
	for (auto key : {"Profile", "ProfileDir", "SceneCollection", "SceneCollectionFile"}) {
		if (config_has_user_value(local, "Basic", key))
			continue;
		const auto *value = config_get_string(studio, "Basic", key);
		if (value && *value)
			config_set_string(local, "Basic", key, value);
	}
}

bool shared()
{
	return !studioConfig.isEmpty();
}

bool studioInputUIEnabled()
{
	// InputUI serves browser sources before scenes are opened. Only use an
	// installation the shared library's owner already enabled in OBS Studio.
	if (!shared() || studioModules.isEmpty())
		return false;
#ifdef OBS_MAX_TESTS
	if (isolatedTest)
		return false;
#endif
	QFile file(studioModules);
	if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024)
		return false;
	const auto modules = QJsonDocument::fromJson(file.readAll()).array();
	for (const auto &item : modules) {
		const auto entry = item.toObject();
		if (entry.value("module_name").toString().compare("InputUI", Qt::CaseInsensitive) == 0)
			return entry.value("enabled").toBool(false);
	}
	return false;
}

bool companion()
{
	if (shared() && !concurrent && studioRunning())
		concurrent = true;
	return shared() && concurrent;
}

QString recoveryFolder()
{
	return rescue;
}

bool usingRecovery()
{
	return !drafts.isEmpty() || !protectedScenes.isEmpty();
}

bool protectProfile(const std::filesystem::path &file)
{
	if (!shared())
		return false;
	const QString path = QString::fromStdWString(file.wstring());
	if (!QFileInfo::exists(path))
		ownedProfiles.insert(path);
	if (ownedProfiles.contains(path))
		return false;
	return companion() || !backup(path);
}

QString readScene(const QString &path)
{
	return drafts.value(path, path);
}

QString beginScene(const QString &path)
{
	if (shared() && !drafts.contains(path)) {
		revisions[path] = fingerprint(path);
		if (!QFileInfo::exists(path))
			createdHere.insert(path);
	}
	return readScene(path);
}

void protectScene(const QString &path)
{
	if (shared())
		protectedScenes.insert(path);
}

QString sceneDestination(const QString &path)
{
	if (!shared())
		return path;
	if (drafts.contains(path))
		return drafts.value(path);
	const bool existing = QFileInfo::exists(path);
	if (!existing && !revisions.contains(path))
		createdHere.insert(path);
	bool safe = !protectedScenes.contains(path) && (createdHere.contains(path) || !companion());
	if (safe && revisions.contains(path)) {
		const auto digest = fingerprint(path);
		safe = revisions.value(path) == digest && (!existing || !digest.isEmpty());
	}
	if (safe && (!existing || createdHere.contains(path) || backup(path)))
		return path;
	// Never replace changes written by another editor after we loaded the
	// scene. Keep our edits editable across collection switches in this run.
	if (!QDir().mkpath(rescue))
		return {};
	const auto draft = QDir(rescue).filePath(QFileInfo(path).fileName());
	drafts.insert(path, draft);
	blog(LOG_WARNING, "[OBS MAX] Preserved the shared scene. Saving local edits to %s", qUtf8Printable(draft));
	return draft;
}

void savedScene(const QString &path)
{
	if (shared() && !drafts.contains(path))
		revisions[path] = fingerprint(path);
}
} // namespace OBSMax::Storage
