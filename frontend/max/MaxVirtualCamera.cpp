// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxVirtualCamera.hpp"
#include "MaxProfiles.hpp"

#include <max-camera-id.hpp>
#include <shared-memory-queue.h>
#include <util/platform.h>
#include <dshow.h>
#include <dbt.h>
#include <ks.h>
#include <ksmedia.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QSet>
#include <QScopeGuard>
#include <QRandomGenerator>
#include <QThreadPool>

namespace OBSMax {
namespace {
const QString classRoot = QStringLiteral("HKEY_CURRENT_USER\\Software\\Classes\\CLSID\\");
const QString cameraCategory = QStringLiteral("{860BB310-5D01-11D0-BD3B-00A0C911CE86}\\Instance\\");
const QString owner = QStringLiteral("OBS MAX Virtual Camera 1");

// One stable DirectShow identity for each number across layouts, profile
// switches, reinstalls and MAX versions. Slot zero is an ownership lock only.
QUuid numberedId(int number)
{
	QByteArray key = QByteArrayLiteral("obs-max/numbered-cameras/v1");
#ifdef OBS_MAX_TESTS
	if (QCoreApplication::arguments().contains("--obs-max-test"))
		key += "/" + QCoreApplication::applicationDirPath().toLower().toUtf8();
#endif
	auto id = QUuid::createUuidV5(QUuid("{9f7998b1-a042-49cd-8741-1c3c8112a716}"), key);
	id.data1 = MaxCameraId::Family;
	id.data2 = MaxCameraId::Version;
	// Windows commonly enumerates these keys in CLSID order. Keep the
	// numeric suffix sortable so camera 2 follows camera 1 even above 9.
	static_assert(VirtualCamera::MaxCount < 256);
	id.data4[7] = static_cast<unsigned char>(number);
	return id;
}

QString modulePath(QSettings::Format view)
{
	const QString bits = view == QSettings::Registry64Format ? "64" : "32";
	const QDir bin(QCoreApplication::applicationDirPath());
	return QDir::toNativeSeparators(QDir::cleanPath(
		bin.absoluteFilePath("../../core/win-dshow/data/obs-virtualcam-module" + bits + ".dll")));
}

/* DirectShow's serialized REGFILTER2 v2 description for a single NV12 output.
 * Byte offsets point to the two GUIDs at the end of the same descriptor.
 * Register under the current user in both registry views, without installing
 * a service or changing the built-in camera. */
QByteArray pinData()
{
	struct Descriptor {
		DWORD version, merit, pins, unused;
		char pin[4];
		DWORD flags, instances, mediaTypes, mediums, category;
		char type[4];
		DWORD reserved, majorOffset, subOffset;
		GUID major, sub;
	};
	const Descriptor data{2, MERIT_DO_NOT_USE, 1, 0, {'0', 'p', 'i', '3'}, REG_PINFLAG_B_OUTPUT, 0, 1, 0,
			      0, {'0', 't', 'y', '3'}, 0, offsetof(Descriptor, major), offsetof(Descriptor, sub),
			      MEDIATYPE_Video, MEDIASUBTYPE_NV12};
	static_assert(sizeof(Descriptor) == 88);
	return QByteArray(reinterpret_cast<const char *>(&data), sizeof(data));
}

bool writePinData(const QString &clsid, QSettings::Format view)
{
	// QSettings stores QByteArray as a UTF-16 @ByteArray(...) wrapper.
	// DirectShow's filter mapper expects the exact REGFILTER2 bytes.
	const auto path = QString("Software\\Classes\\CLSID\\") + cameraCategory + clsid;
	const REGSAM arch = view == QSettings::Registry64Format ? KEY_WOW64_64KEY : KEY_WOW64_32KEY;
	HKEY key = nullptr;
	if (RegOpenKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t *>(path.utf16()), 0,
	                  KEY_SET_VALUE | KEY_QUERY_VALUE | arch, &key) != ERROR_SUCCESS)
		return false;
	const auto closer = qScopeGuard([&] { RegCloseKey(key); });
	const auto blob = pinData();
	const auto *bytes = reinterpret_cast<const BYTE *>(blob.constData());
	const DWORD len = static_cast<DWORD>(blob.size());
	if (RegSetValueExW(key, L"FilterData", 0, REG_BINARY, bytes, len) != ERROR_SUCCESS)
		return false;
	DWORD type = 0, size = len;
	QByteArray verify(blob.size(), '\0');
	return RegQueryValueExW(key, L"FilterData", nullptr, &type, reinterpret_cast<BYTE *>(verify.data()), &size) ==
		       ERROR_SUCCESS && type == REG_BINARY && size == len && verify == blob;
}

QString softwarePath(const QUuid &id)
{
	return "OBSMaxCamera-" + id.toString().toUpper();
}

void notifyDeviceList(const QUuid &id, bool added)
{
	// DirectShow software filters have no bus enumerator. A generic
	// DEVNODES_CHANGED alone does not invalidate cached video-device lists.
	// Publish the same software path the camera exposes in IPropertyBag.
	// A single worker preserves add/remove ordering without blocking Qt.
	static QThreadPool notifications;
	notifications.setMaxThreadCount(1);
	const auto path = softwarePath(id).toStdWString();
	notifications.start([path, added] {
		alignas(DEV_BROADCAST_DEVICEINTERFACE_W) BYTE bytes[
			sizeof(DEV_BROADCAST_DEVICEINTERFACE_W) + 96 * sizeof(wchar_t)]{};
		auto *change = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W *>(bytes);
		if (path.size() >= 96)
			return;
		change->dbcc_size = DWORD(sizeof(*change) + path.size() * sizeof(wchar_t));
		change->dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
		memcpy(bytes + offsetof(DEV_BROADCAST_DEVICEINTERFACE_W, dbcc_name), path.c_str(),
		       (path.size() + 1) * sizeof(wchar_t));
		DWORD_PTR ignored = 0;
		change->dbcc_classguid = GUID{STATIC_KSCATEGORY_VIDEO};
		SendMessageTimeoutW(HWND_BROADCAST, WM_DEVICECHANGE,
				    added ? DBT_DEVICEARRIVAL : DBT_DEVICEREMOVECOMPLETE,
				    reinterpret_cast<LPARAM>(change), SMTO_ABORTIFHUNG | SMTO_BLOCK, 90, &ignored);
		SendNotifyMessageW(HWND_BROADCAST, WM_DEVICECHANGE, DBT_DEVNODES_CHANGED, 0);
	});
}

bool belongsToInstall(QSettings &key, const QString &path)
{
	return key.value("OBSMaxOwner").toString() == owner &&
	       key.value("OBSMaxModule").toString().compare(path, Qt::CaseInsensitive) == 0;
}

// Only adopt a previous installation's idle number if its owner, number
// and deterministic ID all match. Other software and Beta 2 copies retain
// their own registrations. A running MAX holds an exclusive bank claim.
bool belongsToNumber(QSettings &key, const QUuid &id)
{
	const int n = key.value("OBSMaxCameraNumber").toInt();
	return n > 0 && n <= VirtualCamera::MaxCount && key.value("OBSMaxOwner").toString() == owner &&
	       numberedId(n) == id;
}

// Keep a producer-only marker. A reader can hold the last video buffer open
// after OBS MAX exits, so the shared buffer alone cannot indicate ownership.
HANDLE claimProducer(const QUuid &id)
{
	const auto name = MaxCameraId::queueName(static_cast<GUID>(id)) + L".Producer";
	const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, name.c_str());
	if (event && GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(event);
		return nullptr;
	}
	return event;
}
} // namespace

VirtualCamera::VirtualCamera(int n) : id(numberedId(n)), number(n) {}

QString VirtualCamera::name(int n)
{
	if (n <= 0)
		return {};
#ifdef OBS_MAX_TESTS
	if (QCoreApplication::arguments().contains("--obs-max-test"))
		return "OBS MAX - QA-0cd2 Camera " + QString::number(n);
#endif
	return "OBS MAX Camera " + QString::number(n);
}

bool VirtualCamera::claim()
{
	if (!producer)
		producer = claimProducer(id);
	return producer != nullptr;
}

VirtualCamera::~VirtualCamera()
{
	release();
}

void VirtualCamera::recoverInterruptedCameras()
{
	QSet<QUuid> interrupted;
	for (auto format : {QSettings::Registry64Format, QSettings::Registry32Format}) {
		const auto dll = modulePath(format);
		QSettings category(classRoot + cameraCategory, format);
		for (const auto &group : category.childGroups()) {
			const QUuid clsid(group);
			if (!MaxCameraId::belongsToMax(static_cast<GUID>(clsid)) ||
			    group.compare(clsid.toString(), Qt::CaseInsensitive) != 0)
				continue;
			QSettings device(classRoot + cameraCategory + group, format);
			if (belongsToInstall(device, dll) || belongsToNumber(device, clsid))
				interrupted.insert(clsid);
		}
	}
	for (const auto &clsid : interrupted) {
		if (HANDLE claim = claimProducer(clsid)) {
			VirtualCamera camera(clsid);
			camera.removeDevice();
			CloseHandle(claim);
			blog(LOG_INFO, "[OBS MAX] Recovered interrupted camera %s", qUtf8Printable(clsid.toString()));
		}
	}
}

bool VirtualCamera::registerDevice(QString &error, bool repair)
{
	const QString label = name(number);
	bool announce = repair;
	const QString clsid = id.toString().toUpper();
	for (auto format : {QSettings::Registry64Format, QSettings::Registry32Format}) {
		const QString dll = modulePath(format);
		if (!QFileInfo(dll).isFile()) {
			error = "The camera component is missing. Extract the full OBS MAX folder and try again.";
			return false;
		}
		QSettings server(classRoot + clsid, format);
		QSettings device(classRoot + cameraCategory + clsid, format);
		announce |= device.value("FriendlyName").toString() != label ||
			    device.value("DevicePath").toString() != softwarePath(id) ||
			    !belongsToInstall(server, dll);
		for (QSettings *key : {&server, &device}) {
			if (!key->allKeys().isEmpty() && !belongsToInstall(*key, dll) && !belongsToNumber(*key, id)) {
				error = "The camera number belongs to a different installation. Close that copy and repair the list.";
				return false;
			}
			key->setValue("OBSMaxOwner", owner);
			key->setValue("OBSMaxModule", dll);
			key->setValue("OBSMaxCameraNumber", number);
		}

		server.setValue("Default", label);
		server.setValue("OBSMaxWidth", int(advertisedWidth));
		server.setValue("OBSMaxHeight", int(advertisedHeight));
		server.setValue("OBSMaxInterval", int(advertisedInterval));
		if (!running())
			server.setValue("OBSMaxGeneration", 0);
		server.setValue("InprocServer32/Default", dll);
		server.setValue("InprocServer32/ThreadingModel", "Both");
		device.setValue("CLSID", clsid);
		device.setValue("FriendlyName", label);
		// A stable, unique software path prevents clients that use the
		// first matching name from confusing a duplicate with its original.
		device.setValue("DevicePath", softwarePath(id));
		server.sync();
		device.sync();
		if (server.status() != QSettings::NoError || device.status() != QSettings::NoError ||
		    !writePinData(clsid, format)) {
			error = "Windows could not add this camera for your account. Check access and retry.";
			return false;
		}
	}
	registered = true;
	if (announce)
		notifyDeviceList(id, true);
	return true;
}

void VirtualCamera::removeDevice()
{
	const QString clsid = id.toString().toUpper();
	bool removed = false;
	for (auto format : {QSettings::Registry64Format, QSettings::Registry32Format}) {
		const QString dll = modulePath(format);
		for (const QString &key : {cameraCategory + clsid, clsid}) {
			QSettings registry(classRoot + key, format);
			if (belongsToInstall(registry, dll) || belongsToNumber(registry, id)) {
				QSettings parent(classRoot + key.left(key.size() - clsid.size()), format);
				parent.remove(clsid);
				parent.sync();
				if (parent.status() != QSettings::NoError)
					blog(LOG_WARNING, "[OBS MAX] Could not remove camera %s", qUtf8Printable(clsid));
				else
					removed = true;
			}
		}
	}
	registered = false;
	if (removed)
		notifyDeviceList(id, false);
}

bool VirtualCamera::listIdle(QString &error, bool repair)
{
	const VideoProfile idle{"Idle", "Idle", 1280, 720, 1280, 720, 30, 1, {}};
	return list(idle, 0, error, repair);
}

bool VirtualCamera::list(const VideoProfile &profile, int height, QString &error, bool repair)
{
	if (!profile.valid()) {
		error = "Choose an OBS profile with valid video settings.";
		return false;
	}
	obs_video_info info{};
	profile.apply(info, height);
	const auto interval = uint32_t(10000000ULL * info.fps_den / info.fps_num);
	if (registered && !repair && advertisedWidth == info.output_width &&
	    advertisedHeight == info.output_height && advertisedInterval == interval)
		return true;
	if (!claim()) {
		error = "This camera is in use by another MAX window. Close it and repair the list.";
		return false;
	}
	advertisedWidth = info.output_width;
	advertisedHeight = info.output_height;
	advertisedInterval = interval;
	if (registerDevice(error, repair))
		return true;
	// Never tear down a functioning feed because repairing a key failed.
	advertisedWidth = advertisedHeight = advertisedInterval = 0;
	if (!registered)
		removeDevice();
	if (!registered && !running()) {
		CloseHandle(producer);
		producer = nullptr;
	}
	return false;
}

bool VirtualCamera::start(obs_view_t *newView, const VideoProfile &profile, int height,
			  QString &error)
{
	if (video)
		return true;
	obs_video_info ovi{};
	if (!newView || !obs_get_video_info(&ovi) || !ovi.fps_num || !ovi.fps_den) {
		error = "OBS video is still starting. Try again in a moment.";
		return false;
	}

	if (!profile.valid()) {
		error = "Select a valid OBS profile before starting the camera.";
		return false;
	}
	if (!list(profile, height, error))
		return false;
	profile.apply(ovi, height);
	const uint64_t interval = 10000000ULL * ovi.fps_den / ovi.fps_num;
	if (!queue) {
		// Receivers can keep an old frame buffer mapped indefinitely. Publish
		// a new buffer per format change, keeping the actual device ID stable.
		const auto generation = int(QRandomGenerator::global()->bounded(1, INT_MAX));
		const auto name = MaxCameraId::queueName(static_cast<GUID>(id), generation);
		queue = video_queue_create_named(name.c_str(), ovi.output_width, ovi.output_height, interval);
		if (!queue) {
			error = "Could not allocate the camera buffer. Try a smaller output size.";
			return false;
		}
		for (auto format : {QSettings::Registry64Format, QSettings::Registry32Format}) {
			QSettings server(classRoot + id.toString().toUpper(), format);
			if (!belongsToInstall(server, modulePath(format))) {
				error = "The camera registration changed. Choose Repair camera list.";
				stop();
				return false;
			}
			server.setValue("OBSMaxGeneration", generation);
			server.sync();
			if (server.status() != QSettings::NoError) {
				error = "Windows could not update the camera. Choose Repair camera list.";
				stop();
				return false;
			}
		}
		delivered.store(0);
	}

	view = newView;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_PARTIAL;
	ovi.gpu_conversion = true;
	video = obs_view_add_fitted(view, &ovi);
	resumeAt.store(0);
	if (!video || !obs_view_connect_video(video, nullptr, writeFrame, this)) {
		error = "OBS could not start another video feed. Check the output resolution and available GPU memory.";
		stop();
		return false;
	}
	blog(LOG_INFO, "[OBS MAX] Camera started %s (%ux%u)", qUtf8Printable(id.toString()), ovi.output_width,
	     ovi.output_height);
	return true;
}

void VirtualCamera::holdForEditor(bool hold)
{
	// A collection swap temporarily clears OBS sources. Discard frames
	// rendered during that window, including any still in GPU readback.
	if (running())
		resumeAt.store(hold ? UINT64_MAX : os_gettime_ns());
}

void VirtualCamera::writeFrame(void *context, video_data *frame)
{
	auto *camera = static_cast<VirtualCamera *>(context);
	if (frame->timestamp < camera->resumeAt.load())
		return;
	video_queue_write(camera->queue, frame->data, frame->linesize, frame->timestamp);
	++camera->delivered;
}

void VirtualCamera::pauseVideo()
{
	if (video) {
		obs_view_disconnect_video(video, writeFrame, this);
		obs_view_remove(view);
		video = nullptr;
	}
	view = nullptr;
}

void VirtualCamera::stop()
{
	pauseVideo();
	if (queue) {
		blog(LOG_INFO, "[OBS MAX] Camera stopped %s (%llu frames)", qUtf8Printable(id.toString()),
		     static_cast<unsigned long long>(frames()));
	}
	video_queue_close(queue);
	queue = nullptr;
}

void VirtualCamera::release(bool keepListed)
{
	stop();
	if (registered && !keepListed)
		removeDevice();
	registered = false;
	if (producer) {
		CloseHandle(producer);
		producer = nullptr;
	}
}
} // namespace OBSMax
