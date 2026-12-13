// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxSceneLibrary.hpp"
#include "MaxStorage.hpp"
#include <models/SceneCollection.hpp>
#include <widgets/OBSBasic.hpp>
#include <obs-frontend-api.h>
#include <util/util.hpp>

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>
#include <QScopeGuard>
#include <cmath>

namespace OBSMax {
namespace {
SceneChoice identify(obs_source_t *scene)
{
	if (!scene)
		return {};
	return {QString::fromUtf8(obs_source_get_name(scene)), QString::fromUtf8(obs_source_get_uuid(scene))};
}

QJsonObject readCollection(const QString &path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
		return {};
	return QJsonDocument::fromJson(file.readAll()).object();
}

// A camera view is video-only. Avoid duplicate hotkeys, monitoring and UUIDs
// when two collections share their origin or a source appears in several lists.
QJsonObject privateData(QJsonObject data)
{
	data.remove("hotkeys");
	data.remove("canvas_uuid");
	data["uuid"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
	data["mixers"] = 0;
	data["monitoring_type"] = 0;
	data["monitoring_enabled"] = false;
	data["muted"] = true;
	QJsonArray filters;
	for (const auto &filter : data.value("filters").toArray())
		filters.append(privateData(filter.toObject()));
	if (!filters.isEmpty())
		data["filters"] = filters;
	return data;
}

OBSSource sharedCapture(const QJsonObject &data)
{
	if (data.value("id") != "dshow_input" || !data.value("filters").toArray().isEmpty())
		return {};
	const QJsonObject settings = data.value("settings").toObject();
	if (settings.value("video_device_id").toString().isEmpty())
		return {};

	// Some drivers allow one owner. Reuse a matching live capture without
	// changing its settings, audio, volume, filters or visibility.
	struct Match {
		QJsonObject settings;
		OBSSource result;
	} match{settings, {}};
	obs_enum_all_sources([](void *ptr, obs_source_t *source) {
		auto &request = *static_cast<Match *>(ptr);
		if (obs_source_removed(source) || strcmp(obs_source_get_id(source), "dshow_input") != 0 ||
		    obs_source_filter_count(source))
			return true;
		OBSDataAutoRelease other = obs_source_get_settings(source);
		if (QJsonDocument::fromJson(obs_data_get_json(other)).object() != request.settings)
			return true;
		request.result = source;
		return false;
	}, &match);
	return match.result;
}
} // namespace

QJsonObject Selection::json() const
{
	return {{"collection", collection}, {"scene", scene.name}, {"uuid", scene.uuid}};
}

Selection Selection::fromJson(const QJsonObject &data)
{
	return {data.value("collection").toString(), {data.value("scene").toString(), data.value("uuid").toString()}};
}

// Load only the branches needed by a panel. Each saved collection gets its
// own identifiers, so a copied collection cannot resolve a scene item against
// the active editor's names or UUIDs. Sources are shared while views use them.
struct SceneLibrary::SavedCollection {
	QHash<QString, QJsonObject> descriptions;
	QHash<QString, QString> names;
	QHash<QString, OBSWeakSource> sources;
	QSet<QString> loading;
	QList<SceneChoice> choices;
	QString preferred;
	QString path;
	QDateTime modified;

	explicit SavedCollection(const QString &filePath) : path(filePath), modified(QFileInfo(path).lastModified())
	{
		QJsonObject root = readCollection(path);
		if (root.isEmpty())
			root = readCollection(path + ".bak");
		preferred = root.value("current_scene").toString();
		for (const auto &list : {"sources", "groups"}) {
			for (const auto &value : root.value(list).toArray()) {
				const auto source = value.toObject();
				const QString name = source.value("name").toString();
				const QString uuid = source.value("uuid").toString();
				const QString key = uuid.isEmpty() ? "name:" + name : uuid;
				if (name.isEmpty() || descriptions.contains(key))
					continue;
				descriptions.insert(key, source);
				names.insert(name, key);
				if (source.value("id") == "scene")
					choices.append({name, uuid});
			}
		}
		QStringList order;
		for (const auto &entry : root.value("scene_order").toArray())
			order << entry.toObject().value("name").toString();
		std::stable_sort(choices.begin(), choices.end(), [&order](const auto &a, const auto &b) {
			return order.indexOf(a.name) < order.indexOf(b.name);
		});
	}

	OBSSource load(const QString &key, QString &error)
	{
		if (key.isEmpty() || !descriptions.contains(key)) {
			error = "A scene or source is missing. Choose another scene or fix the collection.";
			return {};
		}
		if (auto cached = OBSGetStrongRef(sources.value(key)); cached && !obs_source_removed(cached))
			return cached;
		if (loading.contains(key) || loading.size() >= 128) {
			error = "A scene contains a circular or excessively deep reference.";
			return {};
		}
		loading.insert(key);
		const auto clear = qScopeGuard([&] { loading.remove(key); });
		auto data = privateData(descriptions.value(key));
		const QString name = data.value("name").toString();
		const QString id = data.value("id").toString();
		if (auto capture = sharedCapture(data)) {
			sources.insert(key, OBSGetWeakRef(capture));
			return capture;
		}

		QList<OBSSource> dependencies;
		if (id == "scene" || id == "group") {
			auto settings = data.value("settings").toObject();
			QJsonArray items;
			for (const auto &entry : settings.value("items").toArray()) {
				auto item = entry.toObject();
				if (item.value("group_item_backup").toBool())
					continue;
				QString target = item.value("source_uuid").toString();
				if (!descriptions.contains(target))
					target = names.value(item.value("name").toString());
				const auto childData = descriptions.value(target);
				const auto type = childData.value("versioned_id").toString(childData.value("id").toString());
				const auto flags = obs_get_source_output_flags(type.toUtf8().constData());
				if ((flags & OBS_SOURCE_AUDIO) && !(flags & OBS_SOURCE_VIDEO))
					continue;
				auto child = load(target, error);
				if (!child)
					return {};
				dependencies.append(child);
				item["source_uuid"] = QString::fromUtf8(obs_source_get_uuid(child));
				items.append(item);
			}
			settings["items"] = items;
			data["settings"] = settings;
		}

		auto json = QJsonDocument(data).toJson(QJsonDocument::Compact);
		OBSDataAutoRelease savedData = obs_data_create_from_json(json.constData());
		OBSSourceAutoRelease source = savedData ? obs_load_private_source(savedData) : nullptr;
		if (!source || obs_obj_invalid(source.Get())) {
			error = QString("Cannot load “%1”. Check its source plugin.").arg(name);
			return {};
		}
		obs_source_load2(source);
		sources.insert(key, OBSGetWeakRef(source));
		return source.Get();
	}
};

// OBS relative coordinates preserve height and can clip a wider layout.
// Fit the copied collection once, using the absolute transforms OBS saves
// alongside relative ones. Never change the original file. Children of a
// group remain in group-local coordinates and inherit the group's scale.
void SceneLibrary::fitForImport(QJsonObject &collection)
{
	obs_video_info info{};
	const auto resolution = collection["resolution"].toObject();
	const int oldWidth = resolution["x"].toInt();
	const int oldHeight = resolution["y"].toInt();
	if (!obs_get_video_info(&info) || !info.base_width || !info.base_height || oldWidth < 1 || oldHeight < 1 ||
	    oldWidth > 16384 || oldHeight > 16384)
		return;
	const double width = info.base_width, height = info.base_height;
	if (oldWidth == width && oldHeight == height)
		return;
	const double fit = std::min(width / oldWidth, height / oldHeight);
	const double dx = (width - oldWidth * fit) / 2.0;
	const double dy = (height - oldHeight * fit) / 2.0;
	QSet<QString> sceneIds, sceneNames;
	for (const auto &value : collection.value("sources").toArray()) {
		const auto source = value.toObject();
		if (source["id"] == "scene" && !source["settings"].toObject()["custom_size"].toBool()) {
			const auto id = source["uuid"].toString();
			if (!id.isEmpty())
				sceneIds.insert(id);
			sceneNames.insert(source["name"].toString());
		}
	}
	for (const auto &list : {"sources", "groups"}) {
		auto sources = collection.value(list).toArray();
		for (int i = 0; i < sources.size(); ++i) {
			auto source = sources[i].toObject();
			if (source["id"] != "scene" && source["id"] != "group")
				continue;
			auto settings = source["settings"].toObject();
			const bool root = source["id"] == "scene" && !settings["custom_size"].toBool();
			auto items = settings["items"].toArray();
			for (int j = 0; j < items.size(); ++j) {
				auto item = items[j].toObject();
				if (!item["pos"].isObject() || !item["scale"].isObject())
					continue;
				for (const auto &key : {"pos_rel", "scale_rel", "scale_ref", "bounds_rel"})
					item.remove(key);
				auto adjust = [&](const char *key, double scale, double x = 0, double y = 0) {
					auto vector = item[key].toObject();
					if (!vector.isEmpty()) {
						vector["x"] = vector["x"].toDouble() * scale + x;
						vector["y"] = vector["y"].toDouble() * scale + y;
						item[key] = vector;
					}
				};
				if (root) {
					adjust("pos", fit, dx, dy);
					adjust("bounds", fit);
				}
				// A scene used as a source already contains fitted content.
				// Crop its new padding and avoid applying the fit twice.
				const bool nested = sceneIds.contains(item["source_uuid"].toString()) ||
						    sceneNames.contains(item["name"].toString());
				if (nested) {
					for (const auto &key : {"crop_left", "crop_right", "crop_top", "crop_bottom"}) {
						const bool horizontal = strcmp(key, "crop_left") == 0 || strcmp(key, "crop_right") == 0;
						const double crop = item[key].toInt() * fit + (horizontal ? dx : dy);
						item[key] = int(std::round(std::clamp(crop, 0.0, horizontal ? width - 1 : height - 1)));
					}
					if (!root)
						adjust("scale", 1.0 / fit);
				} else if (root) {
					adjust("scale", fit);
				}
				items[j] = item;
			}
			settings["items"] = items;
			source["settings"] = settings;
			sources[i] = source;
		}
		collection[list] = sources;
	}
	collection["resolution"] = QJsonObject{{"x", width}, {"y", height}};
}

QString SceneLibrary::activeCollection() const
{
	BPtr<char> name = obs_frontend_get_current_scene_collection();
	return QString::fromUtf8(name.Get());
}

Selection SceneLibrary::current() const
{
	return {activeCollection(), identify(main->GetCurrentSceneSource())};
}

Selection SceneLibrary::preferred(const QString &collection)
{
	if (collection == activeCollection())
		return current();
	if (auto entry = saved(collection)) {
		for (const auto &choice : entry->choices)
			if (choice.name == entry->preferred)
				return {collection, choice};
		if (!entry->choices.isEmpty())
			return {collection, entry->choices.first()};
	}
	return {collection, {}};
}

QStringList SceneLibrary::collections() const
{
	QStringList names;
	for (const auto &[key, collection] : main->GetSceneCollectionCache())
		names.append(QString::fromStdString(key));
	names.sort(Qt::CaseInsensitive);
	return names;
}

std::shared_ptr<SceneLibrary::SavedCollection> SceneLibrary::saved(const QString &name)
{
	const auto collection = main->GetSceneCollectionByName(name.toStdString());
	if (!collection)
		return {};
	const QString path = Storage::readScene(QString::fromStdWString(collection->getFilePath().wstring()));
	auto &entry = cache[name];
	if (!entry || entry->path != path || entry->modified != QFileInfo(path).lastModified())
		entry = std::make_shared<SavedCollection>(path);
	return entry;
}

QList<SceneChoice> SceneLibrary::scenes(const QString &name)
{
	if (name != activeCollection()) {
		auto entry = saved(name);
		return entry ? entry->choices : QList<SceneChoice>{};
	}
	QList<SceneChoice> list;
	obs_frontend_source_list scenes{};
	obs_frontend_get_scenes(&scenes);
	for (size_t i = 0; i < scenes.sources.num; ++i)
		list.append(identify(scenes.sources.array[i]));
	obs_frontend_source_list_free(&scenes);
	return list;
}

OBSSource SceneLibrary::resolve(const Selection &choice, QString &error)
{
	if (choice.collection == activeCollection()) {
		OBSSourceAutoRelease source = obs_get_source_by_name(choice.scene.name.toUtf8().constData());
		if (source && obs_source_is_scene(source) && !obs_source_removed(source) &&
		    choice.scene.matches(identify(source)))
			return source.Get();
	} else if (auto collection = saved(choice.collection)) {
		const auto key = choice.scene.uuid.isEmpty() ? collection->names.value(choice.scene.name)
							    : choice.scene.uuid;
		if (collection->descriptions.value(key).value("id") == "scene")
			return collection->load(key, error);
	}
	error = "This scene is unavailable. Pick a scene to resume.";
	return {};
}

void SceneLibrary::invalidate()
{
	cache.clear();
}

void SceneLibrary::prune(const QStringList &visible)
{
	cache.removeIf([&](decltype(cache)::iterator it) { return !visible.contains(it.key()); });
}
} // namespace OBSMax
