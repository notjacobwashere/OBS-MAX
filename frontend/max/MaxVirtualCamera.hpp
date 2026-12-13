// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <obs.h>
#include <QString>
#include <QUuid>
#include <atomic>

struct video_queue;

namespace OBSMax {
struct VideoProfile;
class VirtualCamera final {
public:
	static constexpr int DefaultCount = 3;
	static constexpr int MaxCount = 32;
	static QString name(int number);
	explicit VirtualCamera(int number);
	~VirtualCamera();
	VirtualCamera(const VirtualCamera &) = delete;
	VirtualCamera &operator=(const VirtualCamera &) = delete;

	bool claim();
	bool start(obs_view_t *view, const VideoProfile &profile, int height, QString &error);
	bool list(const VideoProfile &profile, int height, QString &error, bool repair = false);
	bool listIdle(QString &error, bool repair = false);
	void release(bool keepListed = false);
	bool listed() const { return registered; }
	void holdForEditor(bool hold);
	void pauseVideo();
	bool paused() const { return queue && !video; }
	static void recoverInterruptedCameras();
	void stop();
	bool running() const { return queue != nullptr; }
	uint64_t frames() const { return delivered.load(); }
	const QUuid &deviceId() const { return id; }

private:
	explicit VirtualCamera(const QUuid &legacyId) : id(legacyId) {}
	static void writeFrame(void *context, video_data *frame);
	bool registerDevice(QString &error, bool repair);
	void removeDevice();

	QUuid id;
	int number = -1;
	uint32_t advertisedWidth = 0, advertisedHeight = 0, advertisedInterval = 0;
	obs_view_t *view = nullptr;
	void *producer = nullptr;
	video_t *video = nullptr;
	video_queue *queue = nullptr;
	std::atomic<uint64_t> delivered{0};
	std::atomic<uint64_t> resumeAt{0};
	bool registered = false;
};
} // namespace OBSMax
