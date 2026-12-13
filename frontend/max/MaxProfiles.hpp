// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "MaxSceneLibrary.hpp"
#include <util/config-file.h>
#include <QUuid>

namespace OBSMax {
struct VideoProfile {
	QString name, folder;
	uint32_t width = 0, height = 0, outputWidth = 0, outputHeight = 0;
	uint32_t num = 30, den = 1;
	QString error;
	bool valid() const { return !folder.isEmpty() && error.isEmpty() && width && height; }
	QString description(int overrideHeight = 0) const;
	void apply(obs_video_info &video, int overrideHeight) const;
	void applyToEditor(config_t *config) const;
	bool sameVideo(const VideoProfile &other) const;
};

struct Preview {
	QUuid id = QUuid::createUuid();
	QString profile;
	QString caption;
	// -1 picks the first free camera when creating or upgrading a layout.
	// 0 explicitly keeps the preview unassigned.
	int cameraNumber = -1;
	Selection selection;
	int cameraHeight = 0;
	QJsonObject json() const;
	static Preview fromJson(const QJsonObject &obj);
};

QList<VideoProfile> readProfiles(OBSBasic *main);
QString importProfileFolder(const QString &directory, QString &error);
} // namespace OBSMax
