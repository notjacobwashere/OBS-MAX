// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxDock.hpp"
#include "MaxPanel.hpp"
#include "MaxStorage.hpp"
#include <QToolButton>
#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>

#include <OBSApp.hpp>
#include <models/SceneCollection.hpp>
#include <widgets/OBSBasic.hpp>
#include <widgets/OBSBasicPreview.hpp>
#include <util/util.hpp>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QStyle>
#include <QTimer>

namespace OBSMax {
#ifdef OBS_MAX_TESTS
void enableSmokeTest(Dock &dock);
#endif
namespace {
QString editorFolder()
{
	return QString::fromUtf8(config_get_string(App()->GetUserConfig(), "Basic", "ProfileDir"));
}

VideoProfile actualVideo(VideoProfile result)
{
	obs_video_info info{};
	if (!obs_get_video_info(&info))
		return {};
	result.width = info.base_width;
	result.height = info.base_height;
	result.outputWidth = info.output_width;
	result.outputHeight = info.output_height;
	result.num = info.fps_num;
	result.den = info.fps_den;
	return result;
}

bool same(const QString &a, const QString &b)
{
	return a.compare(b, Qt::CaseInsensitive) == 0;
}

QString copyName(const QString &base, int number)
{
	return number > 1 ? base + " (" + QString::number(number) + ")" : base;
}

QLabel *paragraph(const QString &text)
{
	auto *label = new QLabel(text);
	label->setTextFormat(Qt::PlainText);
	label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	label->setWordWrap(true);
	return label;
}

// Only inspect timestamps here. A long-lived dock should see profiles,
// collections and saved non-editor scenes added by the other application.
QByteArray libraryRevision()
{
	if (!Storage::shared())
		return {};
	QByteArray stamp;
	auto add = [&](const QFileInfo &file) {
		stamp.append(file.filePath().toUtf8()).append('\0');
		stamp.append(QByteArray::number(file.size())).append(':');
		stamp.append(QByteArray::number(file.lastModified().toMSecsSinceEpoch())).append('\0');
	};
	const QDir profiles(QString::fromStdWString(App()->userProfilesLocation.wstring()) + "/obs-studio/basic/profiles");
	for (const auto &dir : profiles.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
		add(QFileInfo(dir.filePath() + "/basic.ini"));
	const QDir scenes(QString::fromStdWString(App()->userScenesLocation.wstring()) + "/obs-studio/basic/scenes");
	for (const auto &file : scenes.entryInfoList({"*.json"}, QDir::Files, QDir::Name))
		add(file);
	return stamp;
}

QString uniqueName(const QString &base, const QStringList &names)
{
	QString result = base;
	for (int n = 2; names.contains(result, Qt::CaseInsensitive); ++n)
		result = copyName(base, n);
	return result;
}
} // namespace

Dock::Dock(OBSBasic *owner) : QDockWidget("OBS MAX", owner), main(owner), library(owner)
{
	setObjectName("obsMaxDock");
	setMinimumWidth(288);
	auto *content = new QWidget(this);
	setWidget(content);
	auto *layout = new QVBoxLayout(content);
	layout->setContentsMargins(6, 6, 6, 6);
	layout->setSpacing(6);

	auto *header = new QHBoxLayout();
	header->setSpacing(4);
	auto *mark = new QLabel();
	mark->setObjectName("maxMark");
	mark->setAlignment(Qt::AlignCenter);
	mark->setFixedSize(26, 30);
	mark->setAccessibleName("OBS MAX");
	mark->setToolTip("OBS MAX Beta 2");
	mark->setPixmap(QIcon(":/res/images/obs.png").pixmap(QSize(26, 26), devicePixelRatioF()));
	header->addWidget(mark, 0, Qt::AlignVCenter);
	auto *create = new QPushButton("+ New Preview");
	create->setObjectName("maxNew");
	create->setToolTip("Choose an OBS profile, collection and scene");
	auto *load = new QPushButton("Import");
	load->setObjectName("maxImport");
	load->setToolTip("Add files from another computer or a portable copy of OBS");
	auto *importMenu = new QMenu(load);
	importMenu->addAction("OBS profile folder (video settings)…", this, &Dock::importProfile);
	importMenu->addAction("Scene collections…", this, &Dock::importCollections);
	load->setMenu(importMenu);
	settingsButton = new QToolButton();
	settingsButton->setObjectName("maxSettings");
	settingsButton->setAccessibleName("OBS MAX Settings");
	settingsButton->setToolTip("OBS MAX Settings • Number of virtual cameras");
	settingsButton->setProperty("class", "icon-cogs");
	settingsButton->setIconSize({18, 18});
	connect(settingsButton, &QToolButton::clicked, this, &Dock::cameraSettings);
	auto *options = new QToolButton();
	options->setObjectName("maxOptions");
	options->setAccessibleName("OBS MAX options");
	options->setToolTip("Camera and library options");
	options->setText("⋯");
	options->setPopupMode(QToolButton::InstantPopup);
	tools = new QMenu(options);
	tools->addAction("OBS MAX Settings…", this, &Dock::cameraSettings);
	tools->addAction("Refresh profiles and scenes", this, &Dock::reloadLibrary);
	tools->addAction("Repair camera list", this, &Dock::repairCameras);
	stopAll = tools->addAction("Stop all MAX cameras", this, &Dock::stopAllCameras);
	connect(tools, &QMenu::aboutToShow, this, [this] {
		stopAll->setEnabled(camerasActive());
	});
	if (Storage::shared()) {
		tools->addSeparator();
		tools->addAction("Open saved recovery copies", this, [] {
			QDir parent(Storage::recoveryFolder() + "/..");
			const QString path = QDir::cleanPath(parent.absolutePath());
			if (QDir().mkpath(path))
				QDesktopServices::openUrl(QUrl::fromLocalFile(path));
		});
	}
	options->setMenu(tools);
	settingsButton->setFixedSize(30, 30);
	options->setFixedSize(30, 30);
	options->setProperty("headerButton", true);
	create->setFixedHeight(30);
	load->setFixedHeight(30);
	header->addWidget(create, 1, Qt::AlignVCenter);
	header->addWidget(load, 0, Qt::AlignVCenter);
	header->addWidget(settingsButton, 0, Qt::AlignVCenter);
	header->addWidget(options, 0, Qt::AlignVCenter);
	layout->addLayout(header);
	libraryStatus = paragraph({});
	libraryStatus->setObjectName("maxLibrary");
	libraryStatus->setStyleSheet("color: #aebcce; padding: 2px;");
	layout->addWidget(libraryStatus);
	message = paragraph({});
	message->setObjectName("maxMessage");
	message->hide();
	layout->addWidget(message);
	empty = paragraph("Choose New Preview to open an OBS profile. You can use the same profile more than once.");
	empty->setAlignment(Qt::AlignCenter);
	empty->hide();
	layout->addWidget(empty, 1);

	scroll = new QScrollArea(content);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	// Reserve the same width even if the cards just barely fit vertically.
	// Otherwise the scrollbar changes the card aspect-ratio heights, which
	// can make it disappear and immediately repeat the resize cycle.
	scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
	auto *cards = new QWidget();
	cards->setObjectName("maxCards");
	grid = new QGridLayout(cards);
	grid->setAlignment(Qt::AlignTop);
	grid->setHorizontalSpacing(8);
	grid->setVerticalSpacing(8);
	grid->setContentsMargins(0, 0, 0, 0);
	scroll->setWidget(cards);
	layout->addWidget(scroll, 1);
	scroll->viewport()->installEventFilter(this);
	content->setStyleSheet(R"(
		QWidget#maxCards { background: transparent; }
		QFrame#maxPanel { background: #252a36; border: 1px solid #3a4251; border-radius: 8px; }
		QFrame#maxPanel QLabel { background: transparent; color: #d4dae5; border: none; }
		QFrame#maxPanel QLabel#maxTitle { font-size: 14px; font-weight: 600; color: #ffffff; }
		QFrame#maxPanel QComboBox#maxCamera { color: #bad4ff; }
		QFrame#maxPanel QLabel#maxError, QLabel#maxMessage { color: #ffca85; padding: 3px; }
		QPushButton#maxNew, QPushButton#maxCameraButton {
			background: #315fbc; color: #ffffff; font-weight: 600; border: 1px solid transparent;
			border-radius: 5px; padding: 0 4px;
		}
		QLabel#maxMark { margin: 0; padding: 0; border: none; background: transparent; }
		QPushButton#maxImport { padding: 0 8px; }
		QPushButton#maxNew:hover, QPushButton#maxCameraButton:hover { background: #4175da; }
		QPushButton#maxCameraButton[live="true"] { background: #733845; color: #ffedef; }
		QPushButton#maxCameraButton[live="true"]:hover { background: #924352; }
		QPushButton#maxCameraButton:disabled { background: #383f4c; color: #afb5c1; }
		QPushButton#maxNew:focus, QPushButton#maxCameraButton:focus { border: 1px solid #bfdcff; }
		QToolButton#maxOptions, QToolButton#maxSettings { min-width: 24px; min-height: 24px; padding: 0; }
		QToolButton#maxOptions::menu-indicator { image: none; }
		QToolButton#maxOptions[headerButton="true"] { font-size: 16px; }
		QPushButton#maxNew, QPushButton#maxImport, QToolButton#maxSettings,
		QToolButton#maxOptions[headerButton="true"], QPushButton#maxCameraButton, QPushButton#maxProjector {
			height: 28px; min-height: 28px; max-height: 28px;
			margin: 0; padding-top: 0; padding-bottom: 0; border-width: 1px;
		}
	)");
	connect(create, &QPushButton::clicked, this, &Dock::createPreview);
	refreshTimer = new QTimer(this);
	refreshTimer->setSingleShot(true);
	connect(refreshTimer, &QTimer::timeout, this, &Dock::refresh);
	messageTimer = new QTimer(this);
	messageTimer->setSingleShot(true);
	connect(messageTimer, &QTimer::timeout, message, &QLabel::hide);
	healthTimer = new QTimer(this);
	connect(healthTimer, &QTimer::timeout, this, [this] {
		if (unloading)
			return;
		for (auto *panel : panels)
			panel->poll();
		if (!Storage::shared())
			return;
		const bool companion = Storage::companion();
		if (companion && !config_is_read_only(main->Config()))
			config_set_read_only(main->Config(), true);
		if (QApplication::activePopupWidget() || QApplication::activeModalWidget())
			return;
		const auto latest = libraryRevision();
		// Wait for the next tick before re-reading a file that is being saved.
		if ((!warnedRecovery && (Storage::usingRecovery() || companion)) ||
		    (latest != libraryStamp && latest == pendingStamp))
			reloadLibrary();
		pendingStamp = latest;
	});
}

Dock::~Dock()
{
	shutdown();
}

void Dock::initialize()
{
	if (ready)
		return;
	BPtr<char> file = GetAppConfigPathPtr("obs-studio/obs-max.json");
	settingsPath = QString::fromUtf8(file.Get());
	settingsLock = std::make_unique<QLockFile>(settingsPath + ".lock");
	settingsLock->setStaleLockTime(0);
	writable = !settingsPath.isEmpty() && settingsLock->tryLock(0);
	libraryStamp = libraryRevision();
	profiles = readProfiles(main);
	restore();
	initializeCameras();
	ready = true;
	refresh();
	if (!writable)
		showMessage("Preview settings are in use or read-only. Cameras and saving are disabled in this window.", true);
	else if (!ownsCameras)
		showMessage("Another OBS MAX window controls the cameras. This window can still show previews.", true);
	relayout();
	obs_frontend_add_event_callback(onEvent, this);
	healthTimer->start(1000);
	persist();
	// An explicit command-line request is useful when restarting a live
	// installation. Normal and Windows sign-in launches start on standby.
	QSet<int> startCameras;
	const QString prefix = "--max-start-camera=";
	for (const auto &argument : QCoreApplication::arguments()) {
		if (!argument.startsWith(prefix))
			continue;
		bool valid = false;
		const int number = argument.mid(prefix.size()).toInt(&valid);
		if (valid && number > 0 && number <= cameraCount)
			startCameras.insert(number);
	}
	if (ownsCameras && !startCameras.isEmpty()) {
		QTimer::singleShot(0, this, [this, startCameras] {
			if (!ready || unloading || !ownsCameras)
				return;
			for (auto *panel : panels)
				if (startCameras.contains(panel->setup.cameraNumber) && panel->available && !panel->live())
					panel->toggleCamera();
		});
	}
#ifdef OBS_MAX_TESTS
	enableSmokeTest(*this);
#endif
}

void Dock::beforeCollectionChange()
{
	if (!ready)
		return;
	unloading = true;
	refreshTimer->stop();
	for (auto &camera : cameras) {
		camera->holdForEditor(true);
		camera->pauseVideo();
	}
	for (auto *panel : panels)
		panel->releaseScene();
	library.invalidate();
}

void Dock::afterCollectionChange()
{
	if (!ready)
		return;
	unloading = false;
	refresh();
	for (auto &camera : cameras)
		camera->holdForEditor(false);
}

void Dock::beforeVideoReset()
{
	if (!ready)
		return;
	// obs_reset_video destroys every video mix, including unrelated previews.
	// Detach all of ours first. Keep each Windows device and reader queue alive.
	for (auto &camera : cameras)
		camera->pauseVideo();
}

void Dock::afterVideoReset(bool success)
{
	if (!ready || unloading)
		return;
	if (success) {
		// When another OBS is running, Apply only changes the editor's
		// in-memory config. Keep this override until the disk video changes.
		const QString folder = editorFolder();
		for (const auto &saved : readProfiles(main)) {
			if (saved.folder != folder || !saved.valid())
				continue;
			const auto applied = actualVideo(saved);
			if (applied.valid() && !saved.sameVideo(applied))
				drafts.insert(folder, Draft{saved, applied});
			else
				drafts.remove(folder);
			break;
		}
	}
	refresh();
}

void Dock::updateProfiles()
{
	profiles = readProfiles(main);
	for (auto &profile : profiles) {
		auto it = drafts.find(profile.folder);
		if (it == drafts.end())
			continue;
		if (!profile.valid() || !profile.sameVideo(it->saved) || profile.name != it->saved.name)
			drafts.erase(it);
		else
			profile = it->applied;
	}
	for (const QString &key : drafts.keys())
		if (!findProfile(key).valid())
			drafts.remove(key);
}

void Dock::restoreVideoDraft(const QString &folder, config_t *config)
{
	if (!ready || !drafts.contains(folder))
		return;
	updateProfiles();
	const auto it = drafts.constFind(folder);
	if (it != drafts.cend())
		it->applied.applyToEditor(config);
}

void Dock::collectionRenamed(const QString &oldName, const QString &newName)
{
	for (auto *panel : panels)
		if (panel->setup.selection.collection == oldName)
			panel->setup.selection.collection = newName;
	persist();
}

void Dock::shutdown()
{
	if (!ready)
		return;
	persist();
	ready = false;
	obs_frontend_remove_event_callback(onEvent, this);
	healthTimer->stop();
	refreshTimer->stop();
	for (auto &camera : cameras)
		camera->release(keepListed);
	cameras.clear();
	controller.release();
	ownsCameras = false;
	qDeleteAll(panels);
	panels.clear();
	library.invalidate();
	settingsLock.reset();
}

bool Dock::camerasActive() const
{
	return std::any_of(panels.cbegin(), panels.cend(), [](const Panel *p) { return p->live(); });
}

void Dock::stopAllCameras()
{
	for (auto *panel : panels)
		if (panel->live())
			panel->toggleCamera();
}

void Dock::onEvent(obs_frontend_event event, void *data)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
	case OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED:
	case OBS_FRONTEND_EVENT_PROFILE_RENAMED:
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_LIST_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_RENAMED: {
		auto *dock = static_cast<Dock *>(data);
		QMetaObject::invokeMethod(dock, [dock] {
			if (dock->ready && !dock->unloading)
				dock->refreshTimer->start(30);
		}, Qt::QueuedConnection);
		break;
	}
	default:
		break;
	}
}

VideoProfile Dock::findProfile(const QString &folder) const
{
	for (const auto &p : profiles)
		if (p.folder == folder)
			return p;
	return {};
}

QString Dock::freeName(const QString &requested, const QUuid &except) const
{
	QStringList names;
	for (const auto *panel : panels)
		if (panel->setup.id != except)
			names << panel->setup.caption;
	const int limit = 60;
	const auto base = requested.trimmed().left(limit);
	QString name = base;
	for (int n = 2; names.contains(name, Qt::CaseInsensitive); ++n) {
		const auto suffix = copyName("", n);
		name = base.left(limit - suffix.size()) + suffix;
	}
	return name;
}

Preview Dock::initialPreview() const
{
	Preview result;
	const auto *folder = config_get_string(App()->GetUserConfig(), "Basic", "ProfileDir");
	auto profile = findProfile(QString::fromUtf8(folder));
	if (!profile.valid() && !profiles.isEmpty())
		profile = profiles.first();
	result.profile = profile.folder;
	result.caption = freeName(profile.name.isEmpty() ? "Preview" : profile.name);
	result.cameraNumber = freeCamera();
	result.selection = library.current();
	return result;
}

bool Dock::previewDialog(Preview &draft, Panel *panel)
{
	const bool creating = !panel;
	const bool active = panel && panel->live();
	QDialog dialog(this);
	dialog.setObjectName("maxPreviewDialog");
	dialog.setWindowTitle(creating ? "New Preview" : "Preview settings");
	dialog.setMinimumWidth(460);
	auto *layout = new QFormLayout(&dialog);
	layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
	auto *profile = new QComboBox;
	profile->setObjectName("previewProfile");
	for (const auto &item : profiles)
		profile->addItem(item.name, item.folder);
	profile->setPlaceholderText("Choose an OBS profile");
	profile->setCurrentIndex(profile->findData(draft.profile));
	auto *details = paragraph({});
	details->setStyleSheet("color: #adc6ef;");
	auto *name = new QLineEdit(draft.caption);
	name->setObjectName("previewName");
	name->setMaxLength(60);
	auto *camera = new QComboBox;
	camera->setObjectName("cameraNumber");
	for (int n = 1; n <= cameraCount; ++n)
		if (n == draft.cameraNumber || !assignedPanel(n))
			camera->addItem(VirtualCamera::name(n), n);
	camera->addItem("No camera", 0);
	camera->setCurrentIndex(camera->findData(draft.cameraNumber));
	camera->setEnabled(!active && ownsCameras);
	auto *resolution = new QComboBox;
	resolution->setObjectName("cameraSize");
	resolution->addItem("Use profile output", 0);
	resolution->addItem("1280 × 720  (HD)", 720);
	resolution->addItem("1920 × 1080  (Full HD)", 1080);
	resolution->setCurrentIndex(std::max(0, resolution->findData(draft.cameraHeight)));
	resolution->setEnabled(!active);
	auto *collection = new QComboBox;
	auto *scene = new QComboBox;
	collection->setObjectName("startCollection");
	scene->setObjectName("startScene");
	for (auto *box : {profile, collection, scene}) {
		box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		box->setMinimumContentsLength(15);
	}
	collection->addItems(library.collections());
	collection->setPlaceholderText("Choose a collection");
	collection->setCurrentIndex(collection->findText(draft.selection.collection));
	scene->setPlaceholderText("Choose a scene");
	auto populate = [&] {
		scene->clear();
		if (collection->currentIndex() < 0)
			return;
		const auto selected = collection->currentText();
		const auto pick = selected == draft.selection.collection ? draft.selection : library.preferred(selected);
		int index = -1;
		for (const auto &entry : library.scenes(selected)) {
			if (entry.matches(pick.scene))
				index = scene->count();
			scene->addItem(entry.name, entry.uuid);
		}
		scene->setCurrentIndex(index);
	};
	auto updateDetails = [&] {
		details->setText(findProfile(profile->currentData().toString()).description(resolution->currentData().toInt()));
	};
	bool choseScene = false;
	auto suggest = [&] {
		updateDetails();
		if (!creating)
			return;
		const auto displayName = profile->currentText();
		if (!name->isModified())
			name->setText(freeName(displayName));
		if (!choseScene) {
			const int matching = collection->findText(displayName, Qt::MatchFixedString);
			collection->setCurrentIndex(matching >= 0 ? matching : collection->findText(draft.selection.collection));
		}
	};
	connect(profile, &QComboBox::currentIndexChanged, &dialog, suggest);
	connect(resolution, &QComboBox::currentIndexChanged, &dialog, updateDetails);
	connect(collection, &QComboBox::currentIndexChanged, &dialog, populate);
	connect(collection, &QComboBox::activated, &dialog, [&] { choseScene = true; });
	connect(scene, &QComboBox::activated, &dialog, [&] { choseScene = true; });
	suggest();
	populate();
	layout->addRow("OBS profile", profile);
	layout->addRow(details);
	layout->addRow("Collection", collection);
	layout->addRow("Scene", scene);
	layout->addRow(paragraph("Change any of these later in the preview. The main editor stays on its current profile."));
	layout->addRow("Preview name", name);
	layout->addRow("Camera", camera);
	layout->addRow("Camera size", resolution);
	layout->addRow(paragraph(active ? "Use the camera dropdown on the preview to switch live video. Stop it to change the size preset." :
				  "Choose a free camera or leave this preview unassigned. Use the dropdown on the preview to swap cameras."));
	auto *error = paragraph({});
	error->setObjectName("previewWarning");
	error->setStyleSheet("color: #ffbb7d;");
	error->hide();
	layout->addRow(error);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
	buttons->button(QDialogButtonBox::Ok)->setText(creating ? "Create Preview" : "Save");
	layout->addRow(buttons);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
		QString notice;
		const auto title = name->text().trimmed();
		const int number = camera->currentData().toInt();
		const auto chosen = findProfile(profile->currentData().toString());
		if (!chosen.valid())
			notice = chosen.error.isEmpty() ? "Choose an OBS profile." : chosen.error;
		else if (scene->currentIndex() < 0 || collection->currentIndex() < 0)
			notice = "Choose a collection and a scene.";
		else if (title.isEmpty() || title.contains(QChar::Null))
			notice = "Enter a preview name.";
		else if (freeName(title, draft.id) != title)
			notice = "Another preview has this name. Pick a different one.";
		else if (number && assignedPanel(number) && assignedPanel(number) != panel)
			notice = "That camera is already assigned. Select a free number.";
		if (!notice.isEmpty()) {
			error->setText(notice);
			error->show();
			return;
		}
		draft.caption = title;
		draft.cameraNumber = number;
		draft.profile = chosen.folder;
		draft.selection = {collection->currentText(), {scene->currentText(), scene->currentData().toString()}};
		draft.cameraHeight = resolution->currentData().toInt();
		dialog.accept();
	});
	profile->setFocus();
	return dialog.exec() == QDialog::Accepted;
}

void Dock::createPreview()
{
	if (unloading || !ready)
		return;
	reloadLibrary();
	Preview draft = initialPreview();
	if (previewDialog(draft))
		addPanel(draft);
}

void Dock::editPreview(Panel *panel)
{
	if (!panel || unloading || !ready)
		return;
	auto draft = panel->setup;
	if (previewDialog(draft, panel) && panels.contains(panel)) {
		panel->setup = draft;
		refresh();
	}
}

Panel *Dock::addPanel(Preview preview)
{
	if (unloading)
		return nullptr;
	for (const auto *other : panels)
		if (preview.id == other->setup.id)
			preview.id = QUuid::createUuid();
	if (preview.id.isNull())
		preview.id = QUuid::createUuid();
	preview.caption = freeName(preview.caption.isEmpty() ? "Preview" : preview.caption);
	if (preview.cameraNumber < 0 || preview.cameraNumber > cameraCount || assignedPanel(preview.cameraNumber))
		preview.cameraNumber = freeCamera();
	auto *panel = new Panel(*this, preview);
	panels.append(panel);
	if (ready)
		updateCameraPickers();
	columns = 0;
	if (ready) {
		relayout();
		QTimer::singleShot(0, panel, [this, panel] { scroll->ensureWidgetVisible(panel, 0, 5); });
		persist();
	}
	return panel;
}

void Dock::removePanel(Panel *panel)
{
	if (!panels.removeOne(panel))
		return;
	if (auto *output = panel->camera())
		output->stop();
	panel->releaseScene();
	grid->removeWidget(panel);
	panel->hide();
	panel->deleteLater();
	updateCameraPickers();
	columns = 0;
	relayout();
	persist();
}

void Dock::showMessage(const QString &text, bool warning)
{
	message->setStyleSheet(warning ? "color: #ffca85;" : "color: #bdd4ff;");
	message->setText(text);
	message->show();
	messageTimer->start(8500);
}

void Dock::importCollections()
{
	const auto path = qEnvironmentVariable("APPDATA") + "/obs-studio/basic/scenes";
	auto files = QFileDialog::getOpenFileNames(this, "Copy OBS scene collections", path, "OBS scene collections (*.json)");
	if (files.isEmpty())
		return;
	QStringList added, failures;
	for (const auto &file : files) {
		QString error;
		const auto name = importCollection(file, error);
		if (name.isEmpty())
			failures << QFileInfo(file).fileName() + " — " + error;
		else
			added << name;
	}
	if (!added.isEmpty()) {
		refresh();
		showMessage("Imported " + added.join(", ") + ". Select a collection in any panel.");
	}
	if (!failures.isEmpty()) {
		QMessageBox warning(QMessageBox::Warning, "Could not import some collections", failures.join("\n"),
				    QMessageBox::Ok, this);
		warning.setTextFormat(Qt::PlainText);
		warning.exec();
	}
}

QString Dock::importCollection(const QString &fileName, QString &error)
{
	QFile file(fileName);
	if (!file.open(QIODevice::ReadOnly)) {
		error = file.errorString();
		return {};
	}
	auto data = QJsonDocument::fromJson(file.readAll()).object();
	const auto sources = data.value("sources").toArray();
	if (!std::any_of(sources.begin(), sources.end(), [](const QJsonValue &v) {
		return v.toObject()["id"] == "scene" && !v.toObject()["name"].toString().isEmpty();
	})) {
		error = "No OBS scenes found in this file.";
		return {};
	}
	auto base = data.value("name").toString().trimmed();
	if (base.isEmpty())
		base = QFileInfo(fileName).completeBaseName().trimmed();
	const auto name = uniqueName(base.isEmpty() ? "Imported" : base, library.collections());
	data["name"] = name;
	if (!Storage::shared())
		SceneLibrary::fitForImport(data);
	const QDir directory(QString::fromStdWString(App()->userScenesLocation.wstring()) + "/obs-studio/basic/scenes");
	QSaveFile copy(directory.filePath("Max_" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json"));
	const auto json = QJsonDocument(data).toJson(QJsonDocument::Indented);
	if (!copy.open(QIODevice::WriteOnly) || copy.write(json) != json.size() || !copy.commit()) {
		error = "Could not save a copy. Check the OBS MAX folder is writable.";
		return {};
	}
	main->RefreshSceneCollections(true);
	return name;
}

void Dock::importProfile()
{
	const auto folder = QFileDialog::getExistingDirectory(this, "Import OBS profile video settings • Choose a folder containing basic.ini");
	if (folder.isEmpty())
		return;
	QString error;
	const auto label = importProfileFolder(folder, error);
	if (label.isEmpty()) {
		showMessage(error, true);
		return;
	}
	reloadLibrary();
	showMessage("Added the video settings for " + label + ". Pick it in New Preview.");
}

void Dock::reloadLibrary()
{
	if (!ready || unloading)
		return;
	libraryStamp = libraryRevision();
	main->RefreshProfiles(true);
	main->RefreshSceneCollections(true);
	refresh();
}

void Dock::refresh()
{
	if (!ready || unloading)
		return;
	updateProfiles();
	QStringList visible;
	for (auto *panel : panels) {
		panel->refresh();
		visible << panel->setup.selection.collection;
	}
	library.prune(visible);
	updateCameraPickers();
	const QString origin = Storage::shared() ? "OBS Studio" : "Local library";
	const auto collectionCount = library.collections().size();
	const QString totals = QString("%1  •  %2 %3  •  %4 %5")
		.arg(origin).arg(profiles.size()).arg(profiles.size() == 1 ? "profile" : "profiles")
		.arg(collectionCount).arg(collectionCount == 1 ? "collection" : "collections");
	warnedRecovery = Storage::usingRecovery() || Storage::companion();
	QString note;
	if (Storage::companion())
		note = "\nAnother OBS session was detected. Profile changes are temporary. Scene edits go to ⋯ > Open saved recovery copies.";
	else if (warnedRecovery)
		note = "\nA shared file changed. Find protected edits in ⋯ > Open saved recovery copies.";
	else if (config_is_read_only(main->Config()))
		note = "\nThe current OBS profile is read-only. Check its location and permissions.";
	libraryStatus->setText(totals + note);
	libraryStatus->setToolTip(warnedRecovery ?
		"Another editor was open or changed a shared file. Restart MAX after closing OBS to edit originals." :
		"New Preview automatically refreshes the list of profiles and scenes.");
	persist();
}

void Dock::relayout()
{
	if (!ready)
		return;
	empty->setVisible(panels.isEmpty());
	scroll->setVisible(!panels.isEmpty());
	if (panels.isEmpty())
		return;
	const auto margins = grid->contentsMargins();
	const int width = std::max(1, scroll->viewport()->width() - margins.left() - margins.right());
	const int spacing = grid->horizontalSpacing();
	const int count = std::clamp((width + spacing) / (304 + spacing), 1, int(panels.size()));
	const int previous = columns;
	columns = count;
	const int previewWidth = std::max(1, (width - spacing * (count - 1)) / count - 22);
	for (int i = 0; i < panels.size(); ++i) {
		auto *panel = panels[i];
		if (previous != count) {
			grid->removeWidget(panel);
			grid->addWidget(panel, i / count, i % count, Qt::AlignTop);
			panel->show();
		}
		panel->setPreviewWidth(previewWidth);
	}
}

bool Dock::eventFilter(QObject *object, QEvent *event)
{
	if (ready && object == scroll->viewport() && event->type() == QEvent::Resize && !layoutPending) {
		layoutPending = true;
		QTimer::singleShot(0, this, [this] {
			layoutPending = false;
			relayout();
		});
	}
	return QDockWidget::eventFilter(object, event);
}

void Dock::persist()
{
	if (!ready || unloading || !writable)
		return;
	QJsonArray cards;
	for (const auto *panel : panels)
		cards.append(panel->json());
	const auto json = QJsonDocument(QJsonObject{{"version", 3}, {"previews", cards}, {"keepListed", keepListed},
						    {"cameraCount", cameraCount}})
				  .toJson(QJsonDocument::Indented);
	QSaveFile file(settingsPath);
	if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit())
		showMessage("Unable to save previews. Check free space and folder permissions.", true);
}

void Dock::restore()
{
	QFile file(settingsPath);
	if (file.exists()) {
		if (file.open(QIODevice::ReadOnly)) {
			const auto root = QJsonDocument::fromJson(file.readAll()).object();
			file.close();
			const int version = root["version"].toInt();
			if ((version == 2 || version == 3) && root["previews"].isArray()) {
				if (version == 3) {
					const int count = root["cameraCount"].toInt(-1);
					if (count >= 0 && count <= VirtualCamera::MaxCount)
						cameraCount = count;
					keepListed = root["keepListed"].toBool(true);
				} else if (writable && !QFileInfo::exists(settingsPath + ".beta2.bak") &&
					   !file.copy(settingsPath + ".beta2.bak")) {
					writable = false;
				}
				for (const auto &value : root["previews"].toArray())
					if (value.isObject())
						addPanel(Preview::fromJson(value.toObject()));
				return;
			}
			if (root["version"].toInt() == 1 && root["profiles"].isArray() && root["panels"].isArray()) {
				// One-time migration of Beta 1's open cards. Keep originals
				// intact and map them to the main OBS profile where needed.
				if (writable && !file.copy(settingsPath + ".beta1.bak"))
					writable = false;
				for (const auto &value : root["panels"].toArray()) {
					const auto old = value.toObject();
					auto preview = initialPreview();
					preview.id = QUuid(old["id"].toString());
					preview.selection = Selection::fromJson(old);
					for (const auto &v : root["profiles"].toArray()) {
						const auto p = v.toObject();
						if (p["id"] != old["profile"])
							continue;
						const int n = old["copy"].toInt();
						preview.caption = copyName(p["name"].toString(), n);
						preview.cameraHeight = Preview::fromJson(p).cameraHeight;
						for (const auto &native : profiles)
							if (same(native.name, p["name"].toString()))
								preview.profile = native.folder;
						break;
					}
					addPanel(preview);
				}
				return;
			}
		}
		const auto backup = settingsPath + "." + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".bak";
		if (writable && file.copy(backup))
			showMessage("An unreadable layout was backed up beside obs-max.json. Started a fresh layout.", true);
		else
			writable = false;
	}
	if (!profiles.isEmpty())
		addPanel(initialPreview());
}
} // namespace OBSMax
