// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <QDir>
#include <QFileInfo>
#include <QSettings>

namespace OBSMax::Startup {
inline const QString valueName = QStringLiteral("OBS MAX");

inline QString command(const QString &applicationDir, const QStringList &arguments)
{
	const auto launcher = QDir::cleanPath(applicationDir + "/../../OBS MAX.exe");
	if (!QFileInfo(launcher).isFile())
		return {};
	QString result = '"' + QDir::toNativeSeparators(launcher) + '"';
	if (arguments.contains("--max-isolated") || arguments.contains("--portable") || arguments.contains("-p"))
		result += " --max-isolated";
	return result;
}

inline QString validate(bool enabled, const QString &command)
{
	if (enabled && command.isEmpty())
		return "Extract the full OBS MAX folder, including OBS MAX.exe, before enabling startup.";
	// Windows limits Run key commands to 260 characters.
	if (enabled && command.size() >= 260)
		return "Move OBS MAX to a shorter folder path before enabling Windows startup.";
	return {};
}

inline bool save(QSettings &settings, const QVariant &previous, bool enabled, const QString &command)
{
	settings.sync();
	if (settings.status() != QSettings::NoError || settings.value(valueName) != previous ||
	    !validate(enabled, command).isEmpty())
		return false;
	if (enabled)
		settings.setValue(valueName, command);
	else
		settings.remove(valueName);
	settings.sync();
	return settings.status() == QSettings::NoError;
}
} // namespace OBSMax::Startup
