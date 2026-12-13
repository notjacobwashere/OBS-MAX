// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "MaxDock.hpp"
#include "MaxVirtualCamera.hpp"
#include <QFrame>
#include <QPointer>
#include <atomic>

class OBSQTDisplay;
class OBSProjector;
class QComboBox;
class QPushButton;

namespace OBSMax {
class Panel final : public QFrame {
public:
	Panel(Dock &owner, Preview setup);
	~Panel() override;
	void refresh();
	void releaseScene();
	void poll();
	void setPreviewWidth(int width);
	QString cameraName() const { return VirtualCamera::name(setup.cameraNumber); }
	bool live() const { return camera() && camera()->running(); }
	QJsonObject json() const { return setup.json(); }
	Preview setup;
private:
	friend class Dock;
	friend class ::OBSProjector;
#ifdef OBS_MAX_TESTS
	friend class SmokeTest;
#endif
	Dock &dock;
	VirtualCamera *camera() const { return dock.cameraAt(setup.cameraNumber); }
	VideoProfile video;
	obs_view_t *view = nullptr;
	OBSQTDisplay *preview;
	QLabel *title;
	QComboBox *cameraBox;
	QLabel *status;
	QLabel *issue;
	QLabel *format;
	QComboBox *profileBox;
	QComboBox *collectionBox;
	QComboBox *sceneBox;
	QPushButton *cameraButton;
	QPushButton *projectButton;
	QList<QPointer<OBSProjector>> projectors;
	std::atomic<uint64_t> canvas{0};
	uint64_t lastFrames = 0;
	int idleSeconds = 0;
	bool available = false;
	int lastWidth = 0;

	static void draw(void *context, uint32_t width, uint32_t height);
	void chooseProfile(int index);
	void chooseCollection(int index);
	void chooseScene(int index);
	void updateCameraPicker();
	void toggleCamera();
	void openProjector(int monitor);
	void addProjectorActions(QMenu *menu);
	void updateProjectors();
	bool eventFilter(QObject *object, QEvent *event) override;
	void updateState();
	void showError(const QString &text);
};
} // namespace OBSMax
