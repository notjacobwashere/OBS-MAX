// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <obs.hpp>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QStringList>
#include <memory>

class OBSBasic;

namespace OBSMax {
struct SceneChoice {
	QString name;
	QString uuid;

	bool matches(const SceneChoice &other) const
	{
		return uuid.isEmpty() || other.uuid.isEmpty() ? name == other.name : uuid == other.uuid;
	}
};

struct Selection {
	QString collection;
	SceneChoice scene;

	QJsonObject json() const;
	static Selection fromJson(const QJsonObject &data);
};

class SceneLibrary {
public:
	explicit SceneLibrary(OBSBasic *owner) : main(owner) {}
	static void fitForImport(QJsonObject &collection);
	QString activeCollection() const;
	Selection current() const;
	Selection preferred(const QString &collection);
	QStringList collections() const;
	QList<SceneChoice> scenes(const QString &name);
	OBSSource resolve(const Selection &choice, QString &error);
	void invalidate();
	void prune(const QStringList &visible);

private:
	struct SavedCollection;
	std::shared_ptr<SavedCollection> saved(const QString &name);
	OBSBasic *main;
	QHash<QString, std::shared_ptr<SavedCollection>> cache;
};
} // namespace OBSMax
