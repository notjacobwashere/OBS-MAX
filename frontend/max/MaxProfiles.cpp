// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxProfiles.hpp"
#include <OBSApp.hpp>
#include <widgets/OBSBasic.hpp>
#include <util/config-file.h>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <util/util.hpp>

namespace OBSMax {
namespace {
void readRate(config_t *ini, VideoProfile &v)
{
	const auto type = config_get_uint(ini, "Video", "FPSType");
	if (type == 1) {
		v.num = uint32_t(config_get_uint(ini, "Video", "FPSInt"));
	} else if (type == 2) {
		v.num = uint32_t(config_get_uint(ini, "Video", "FPSNum"));
		v.den = uint32_t(config_get_uint(ini, "Video", "FPSDen"));
	} else {
		const auto rate = QString::fromUtf8(config_get_string(ini, "Video", "FPSCommon")).simplified();
		if (rate == "24 NTSC" || rate == "23.976") {
			v.num = 24000;
			v.den = 1001;
		} else if (rate == "29.97" || rate == "59.94") {
			v.num = rate == "29.97" ? 30000 : 60000;
			v.den = 1001;
		} else if (!rate.isEmpty()) {
			v.num = rate.section(' ', 0, 0).toUInt();
		}
	}
	if (!v.den || !v.num || v.num < v.den || uint64_t(v.num) > 240ULL * v.den)
		v.error = "Invalid frame rate. Open this profile in OBS and check Settings > Video.";
}

VideoProfile readOne(const OBSProfile &entry)
{
	VideoProfile v;
	v.folder = QString::fromStdString(entry.directoryName);
	v.name = QString::fromStdString(entry.name);
	ConfigFile ini;
	if (ini.Open(entry.profileFile.u8string().c_str(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS) {
		v.error = "Profile is missing. Select another OBS profile.";
		return v;
	}
	obs_video_info base{};
	obs_get_video_info(&base);
	auto size = [&](const char *key, uint32_t fallback) {
		const auto value = config_has_user_value(ini, "Video", key) ?
					   config_get_uint(ini, "Video", key) : uint64_t(fallback);
		if (value < 32 || value > 16384)
			v.error = "Invalid profile size. Check Settings > Video in OBS.";
		return uint32_t(value);
	};
	v.width = size("BaseCX", base.base_width);
	v.height = size("BaseCY", base.base_height);
	v.outputWidth = size("OutputCX", v.width) & ~3U;
	v.outputHeight = size("OutputCY", v.height) & ~1U;
	readRate(ini, v);
	return v;
}
} // namespace

QString VideoProfile::description(int overrideHeight) const
{
	if (!valid())
		return error;
	obs_video_info info{};
	apply(info, overrideHeight);
	const auto fps = QString::number(double(num) / den, 'g', 5);
	return QString("%1 × %2 canvas   •   %3 × %4 at %5 fps")
		.arg(width).arg(height).arg(info.output_width).arg(info.output_height).arg(fps);
}

void VideoProfile::apply(obs_video_info &video, int overrideHeight) const
{
	video.base_width = width;
	video.base_height = height;
	video.output_width = outputWidth;
	video.output_height = outputHeight;
	video.fps_num = num;
	video.fps_den = den;
	if (overrideHeight == 720 || overrideHeight == 1080) {
		video.output_height = uint32_t(overrideHeight);
		video.output_width = video.output_height * 16 / 9;
	}
}

void VideoProfile::applyToEditor(config_t *config) const
{
	if (!valid() || !config)
		return;
	config_set_uint(config, "Video", "BaseCX", width);
	config_set_uint(config, "Video", "BaseCY", height);
	config_set_uint(config, "Video", "OutputCX", outputWidth);
	config_set_uint(config, "Video", "OutputCY", outputHeight);
	VideoProfile old;
	readRate(config, old);
	if (num != old.num || den != old.den) {
		config_set_uint(config, "Video", "FPSType", 2);
		config_set_uint(config, "Video", "FPSNum", num);
		config_set_uint(config, "Video", "FPSDen", den);
	}
}

bool VideoProfile::sameVideo(const VideoProfile &other) const
{
	return width == other.width && height == other.height && outputWidth == other.outputWidth &&
	       outputHeight == other.outputHeight && num == other.num && den == other.den;
}

QJsonObject Preview::json() const
{
	auto obj = selection.json();
	obj["id"] = id.toString(QUuid::WithoutBraces);
	obj["profile"] = profile;
	obj["caption"] = caption;
	obj["cameraNumber"] = cameraNumber;
	obj["cameraHeight"] = cameraHeight;
	return obj;
}

Preview Preview::fromJson(const QJsonObject &obj)
{
	Preview result;
	result.id = QUuid(obj["id"].toString());
	result.profile = obj["profile"].toString();
	result.caption = obj["caption"].toString().trimmed().left(60);
	result.cameraNumber = obj["cameraNumber"].toInt(-1);
	result.selection = Selection::fromJson(obj);
	const auto h = obj["cameraHeight"].toInt();
	if (h == 720 || h == 1080)
		result.cameraHeight = h;
	return result;
}

QList<VideoProfile> readProfiles(OBSBasic *main)
{
	QList<VideoProfile> list;
	for (const auto &[name, profile] : main->GetProfileCache())
		list.append(readOne(profile));
	std::sort(list.begin(), list.end(), [](const auto &a, const auto &b) {
		return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
	});
	return list;
}

// Extra profiles exported from another PC or a portable OBS installation
// enter the normal OBS profile folder atomically. Only the video/settings
// file is needed. Never import stream-service credentials or login state.
QString importProfileFolder(const QString &directory, QString &error)
{
	const QDir source(directory);
	const QString original = source.filePath("basic.ini");
	ConfigFile ini;
	if (!QFileInfo(original).isFile() || ini.Open(original.toUtf8().constData(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS) {
		error = "Choose an exported OBS profile folder containing basic.ini.";
		return {};
	}
	const auto name = QString::fromUtf8(config_get_string(ini, "General", "Name")).trimmed();
	if (name.isEmpty() || !config_has_user_value(ini, "Video", "BaseCX") ||
	    !config_has_user_value(ini, "Video", "BaseCY")) {
		error = "This folder does not contain a saved OBS video profile.";
		return {};
	}
	const auto video = readOne({name.toStdString(), "Imported", std::filesystem::path(directory.toStdWString()),
				    std::filesystem::path(original.toStdWString())});
	if (!video.valid()) {
		error = video.error;
		return {};
	}
	const QDir target(QString::fromStdWString(App()->userProfilesLocation.wstring()) + "/obs-studio/basic/profiles");
	for (const auto &folder : target.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
		ConfigFile other;
		const auto existing = QDir(folder.filePath()).filePath("basic.ini");
		if (other.Open(existing.toUtf8().constData(), CONFIG_OPEN_EXISTING) != CONFIG_SUCCESS)
			continue;
		const auto label = QString::fromUtf8(config_get_string(other, "General", "Name"));
		if (name.compare(label, Qt::CaseInsensitive) == 0) {
			error = "This OBS profile is already available. Choose it in New Preview.";
			return {};
		}
	}
	QString leaf = source.dirName();
	if (leaf.isEmpty() || leaf == "." || leaf == ".." || leaf.contains(':'))
		leaf = "Profile";
	QString unique = leaf;
	for (int n = 2; target.exists(unique); ++n)
		unique = leaf + "_" + QString::number(n);
	QTemporaryDir pending(target.absolutePath() + "/.max-import-XXXXXX");
	if (!pending.isValid()) {
		error = "OBS cannot write to this profiles folder.";
		return {};
	}
	const auto destination = pending.filePath("basic.ini");
	// Start with an empty INI and copy video keys only. The editor fills
	// the normal defaults when this profile is opened for the first time.
	ConfigFile out;
	if (out.Open(destination.toUtf8().constData(), CONFIG_OPEN_ALWAYS) != CONFIG_SUCCESS) {
		error = "Could not prepare the profile file.";
		return {};
	}
	config_set_string(out, "General", "Name", name.toUtf8().constData());
	for (auto key : {"BaseCX", "BaseCY", "OutputCX", "OutputCY", "FPSType", "FPSCommon", "FPSInt",
			 "FPSNum", "FPSDen", "ColorSpace", "ColorFormat", "ColorRange", "ScaleType",
			 "SdrWhiteLevel", "HdrNominalPeakLevel"}) {
		if (const char *value = config_get_string(ini, "Video", key))
			config_set_string(out, "Video", key, value);
	}
	if (out.Save() != CONFIG_SUCCESS || !QDir().rename(pending.path(), target.filePath(unique))) {
		error = "Could not add this OBS profile. Check the folder permissions.";
		return {};
	}
	pending.setAutoRemove(false);
	return name;
}
} // namespace OBSMax
