// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "MaxProfiles.hpp"
#include "MaxVirtualCamera.hpp"
#include <vector>
#include <memory>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#include <QDockWidget>
#include <QUuid>

class QGridLayout;
class QLabel;
class QLockFile;
class QMenu;
class QScrollArea;
class QTimer;
class QToolButton;

namespace OBSMax {
class Panel;
class Dock final : public QDockWidget {
public:
	explicit Dock(OBSBasic *owner);
	~Dock() override;
	void initialize();
	void beforeCollectionChange();
	void afterCollectionChange();
	void beforeVideoReset();
	void afterVideoReset(bool success);
	void restoreVideoDraft(const QString &folder, config_t *config);
	void collectionRenamed(const QString &oldName, const QString &newName);
	void shutdown();
	bool camerasActive() const;
	QSize sizeHint() const override { return {375, 650}; }

private:
	friend class Panel;
#ifdef OBS_MAX_TESTS
	friend class SmokeTest;
#endif
	OBSBasic *main;
	SceneLibrary library;
	QList<VideoProfile> profiles;
	struct Draft {
		VideoProfile saved;
		VideoProfile applied;
	};
	QHash<QString, Draft> drafts;
	QList<Panel *> panels;
	VirtualCamera controller{0};
	std::vector<std::unique_ptr<VirtualCamera>> cameras;
	int cameraCount = VirtualCamera::DefaultCount;
	bool ownsCameras = false;
	QString settingsPath;
	std::unique_ptr<QLockFile> settingsLock;
	bool writable = false;
	QGridLayout *grid;
	QScrollArea *scroll;
	QLabel *empty;
	QLabel *message;
	QLabel *libraryStatus;
	QMenu *tools;
	QToolButton *settingsButton;
	QAction *stopAll;
	QTimer *refreshTimer;
	QTimer *healthTimer;
	QTimer *messageTimer;
	bool ready = false;
	bool unloading = false;
	bool keepListed = true;
	bool warnedRecovery = false;
	QByteArray libraryStamp;
	QByteArray pendingStamp;
	int columns = 0;
	bool layoutPending = false;

	VideoProfile findProfile(const QString &folder) const;
	void updateProfiles();
	Preview initialPreview() const;
	QString freeName(const QString &name, const QUuid &except = {}) const;
	bool previewDialog(Preview &draft, Panel *panel = nullptr);
	void createPreview();
	void editPreview(Panel *panel);
	Panel *addPanel(Preview preview);
	void removePanel(Panel *panel);
	void importCollections();
	QString importCollection(const QString &fileName, QString &error);
	void importProfile();
	void reloadLibrary();
	void refresh();
	void relayout();
	void stopAllCameras();
	VirtualCamera *cameraAt(int number) const;
	Panel *assignedPanel(int number) const;
	int freeCamera() const;
	void initializeCameras();
	void updateCameraPickers();
	void assignCamera(Panel *panel, int number);
	void cameraSettings();
	bool setCameraCount(int count, QString &error);
	bool listCamera(int number, QString &error, bool repair = false);
	void repairCameras();
	void persist();
	void restore();
	void showMessage(const QString &text, bool warning = false);
	static void onEvent(obs_frontend_event event, void *data);
	bool eventFilter(QObject *object, QEvent *event) override;
};
} // namespace OBSMax
