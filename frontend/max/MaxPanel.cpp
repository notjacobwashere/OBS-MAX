// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxPanel.hpp"

#include <components/Multiview.hpp>
#include <utility/display-helpers.hpp>
#include <widgets/OBSBasic.hpp>
#include <widgets/OBSQTDisplay.hpp>
#include <widgets/OBSProjector.hpp>
#include <OBSApp.hpp>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QScreen>

#include <QAbstractItemView>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>
#include <QWheelEvent>

namespace OBSMax {
namespace {
// Scrolling through camera cards must never switch a live feed.
class Picker final : public QComboBox {
public:
	explicit Picker(const QString &name)
	{
		setAccessibleName(name);
		setToolTip(name);
		setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		setMinimumContentsLength(6);
		setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
		setFocusPolicy(Qt::StrongFocus);
	}

protected:
	void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

QLabel *plainText(const QString &text, const char *object)
{
	auto *label = new QLabel(text);
	label->setTextFormat(Qt::PlainText);
	label->setObjectName(object);
	label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	return label;
}
} // namespace

Panel::Panel(Dock &owner, Preview initial)
	: QFrame(nullptr), setup(std::move(initial)), dock(owner)
{
	setObjectName("maxPanel");
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	view = obs_view_create_preview();
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(10, 8, 10, 10);
	layout->setSpacing(6);

	auto *heading = new QHBoxLayout();
	title = plainText({}, "maxTitle");
	status = plainText("Off", "maxState");
	status->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
	auto *more = new QToolButton();
	more->setText(QString::fromUtf8("⋯"));
	more->setAccessibleName("Preview options");
	more->setToolTip("Preview options");
	more->setPopupMode(QToolButton::InstantPopup);
	more->setObjectName("maxOptions");
	auto *menu = new QMenu(more);
	menu->addAction("Preview settings…", this, [this] { dock.editPreview(this); });
	menu->addAction("Use scene from editor", this, [this] {
		if (!dock.unloading) {
			setup.selection = dock.library.current();
			refresh();
			dock.persist();
		}
	});
	menu->addSeparator();
	addProjectorActions(menu);
	menu->addSeparator();
	menu->addAction("Close preview", this, [this] { dock.removePanel(this); });
	more->setMenu(menu);
	heading->addWidget(title, 1);
	heading->addWidget(status);
	heading->addWidget(more);
	layout->addLayout(heading);

	preview = new OBSQTDisplay(this);
	preview->setObjectName("maxPreview");
	preview->setToolTip("Double-click for a windowed projector. Right-click for more projector options.");
	preview->installEventFilter(this);
	preview->setContextMenuPolicy(Qt::CustomContextMenu);
	connect(preview, &QWidget::customContextMenuRequested, this, [this](QPoint pos) {
		if (!available || dock.unloading)
			return;
		QMenu popup(this);
		addProjectorActions(&popup);
		popup.exec(preview->mapToGlobal(pos));
	});
	preview->SetDisplayBackgroundColor(QColor(12, 15, 20));
	preview->setFixedHeight(144);
	preview->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
	connect(preview, &OBSQTDisplay::DisplayCreated, this, [this] {
		obs_display_add_draw_callback(preview->GetDisplay(), draw, this);
	});
	layout->addWidget(preview);

	auto *choices = new QGridLayout();
	choices->setColumnStretch(1, 1);
	choices->setVerticalSpacing(5);
	profileBox = new Picker("OBS profile");
	profileBox->setObjectName("maxProfile");
	collectionBox = new Picker("Scene collection");
	collectionBox->setObjectName("maxCollection");
	sceneBox = new Picker("Scene");
	sceneBox->setObjectName("maxScene");
	choices->addWidget(new QLabel("Profile"), 0, 0);
	choices->addWidget(profileBox, 0, 1, 1, 2);
	choices->addWidget(new QLabel("Collection"), 1, 0);
	choices->addWidget(collectionBox, 1, 1, 1, 2);
	choices->addWidget(new QLabel("Scene"), 2, 0);
	choices->addWidget(sceneBox, 2, 1, 1, 2);
	cameraBox = new Picker("Virtual camera");
	cameraBox->setObjectName("maxCamera");
	choices->addWidget(new QLabel("Camera"), 3, 0);
	choices->addWidget(cameraBox, 3, 1, 1, 2);
	connect(cameraBox, &QComboBox::activated, this, [this](int index) {
		if (index < 0)
			return;
		const int number = cameraBox->itemData(index).toInt();
		// Restore the previous value until the assignment is confirmed.
		cameraBox->setCurrentIndex(cameraBox->findData(setup.cameraNumber));
		if (number == -2)
			dock.cameraSettings();
		else
			dock.assignCamera(this, number);
	});
	layout->addLayout(choices);
	format = plainText({}, "maxFormat");
	layout->addWidget(format);

	issue = plainText({}, "maxError");
	issue->setWordWrap(true);
	issue->hide();
	layout->addWidget(issue);
	cameraButton = new QPushButton("Start Virtual Camera");
	cameraButton->setObjectName("maxCameraButton");
	cameraButton->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
	projectButton = new QPushButton("Projector");
	projectButton->setObjectName("maxProjector");
	projectButton->setStyleSheet("QPushButton#maxProjector { padding-left: 9px; padding-right: 22px; }"
				     "QPushButton#maxProjector::menu-indicator { subcontrol-origin: padding; right: 7px; }");
	projectButton->setToolTip("Show this preview in its own window or on a monitor");
	auto *projects = new QMenu(projectButton);
	addProjectorActions(projects);
	projectButton->setMenu(projects);
	auto *buttons = new QHBoxLayout();
	buttons->setSpacing(5);
	buttons->addWidget(cameraButton, 1);
	buttons->addWidget(projectButton);
	layout->addLayout(buttons);
	connect(profileBox, &QComboBox::activated, this, &Panel::chooseProfile);
	connect(collectionBox, &QComboBox::activated, this, &Panel::chooseCollection);
	connect(sceneBox, &QComboBox::activated, this, &Panel::chooseScene);
	connect(cameraButton, &QPushButton::clicked, this, &Panel::toggleCamera);
	refresh();
}

Panel::~Panel()
{
	// Removing the OBS display callback is synchronous with its draw thread.
	// Projectors must release callbacks before their card's view is destroyed.
	for (auto &projector : projectors)
		delete projector.data();
	projectors.clear();
	// The dock detaches the feed synchronously before deleteLater().
	if (auto *display = preview->GetDisplay())
		obs_display_remove_draw_callback(display, draw, this);
	preview->DestroyDisplay();
	obs_view_destroy(view);
}

void Panel::draw(void *context, uint32_t width, uint32_t height)
{
	const auto *panel = static_cast<Panel *>(context);
	const auto size = panel->canvas.load();
	if (size)
		obs_view_render_fitted_preview(panel->view, width, height, uint32_t(size >> 32), uint32_t(size));
}

void Panel::setPreviewWidth(int width)
{
	lastWidth = std::max(1, width);
	const auto h = video.valid() ? double(lastWidth) * video.height / video.width : double(lastWidth) * 9 / 16;
	const int height = std::clamp(int(h), 72, 410);
	if (preview->height() != height)
		preview->setFixedHeight(height);
}

void Panel::releaseScene()
{
	obs_view_set_source(view, 0, nullptr);
	available = false;
}

void Panel::updateCameraPicker()
{
	QSignalBlocker block(cameraBox);
	cameraBox->clear();
	int popupWidth = 0;
	for (int n = 1; n <= dock.cameraCount; ++n) {
		const auto *other = dock.assignedPanel(n);
		QString label = VirtualCamera::name(n);
		if (other && other != this)
			label += (other->live() ? "  •  Live — " : "  •  ") + other->setup.caption;
		popupWidth = std::max(popupWidth, cameraBox->fontMetrics().horizontalAdvance(label) + 52);
		cameraBox->addItem(label, n);
		cameraBox->setItemData(n - 1, label, Qt::ToolTipRole);
	}
	cameraBox->addItem("No camera", 0);
	cameraBox->insertSeparator(cameraBox->count());
	cameraBox->addItem("Camera settings…", -2);
	// Keep the number readable in narrow docks, even when an assigned
	// preview has a long name. Only the popup expands, never the card.
	cameraBox->view()->setTextElideMode(Qt::ElideRight);
	cameraBox->view()->setMinimumWidth(std::clamp(popupWidth, 230, 520));
	cameraBox->setCurrentIndex(cameraBox->findData(setup.cameraNumber));
	cameraBox->setEnabled(dock.ownsCameras);
	cameraBox->setToolTip(setup.cameraNumber > 0 ?
		"Choose " + cameraName() + " in your video app. Selecting another preview’s camera swaps assignments." :
		"Choose a camera or open Camera settings to add more. You can use this preview without a camera.");
	updateState();
}

void Panel::refresh()
{
	if (dock.unloading)
		return;
	auto &selection = setup.selection;
	const auto next = dock.findProfile(setup.profile);
	const bool newFormat = live() && !video.sameVideo(next);
	auto *output = camera();
	const bool restart = newFormat || (output && output->paused());
	if (newFormat)
		output->stop();
	video = next;
	canvas.store(video.valid() ? (uint64_t(video.width) << 32) | video.height : 0);
	if (lastWidth)
		setPreviewWidth(lastWidth);
	title->setText(setup.caption);
	title->setToolTip(setup.caption);
	format->setText(video.description(setup.cameraHeight));
	format->setToolTip(format->text());
	profileBox->clear();
	for (const auto &profile : dock.profiles)
		profileBox->addItem(profile.name, profile.folder);
	profileBox->setPlaceholderText("Profile unavailable");
	profileBox->setCurrentIndex(profileBox->findData(setup.profile));
	profileBox->setToolTip(video.name + "\n" + format->text());
	collectionBox->clear();
	collectionBox->addItems(dock.library.collections());
	collectionBox->setPlaceholderText(selection.collection + " (missing)");
	collectionBox->setCurrentIndex(collectionBox->findText(selection.collection));
	collectionBox->setToolTip("Collection • " + selection.collection);
	sceneBox->clear();
	const auto choices = dock.library.scenes(selection.collection);
	int selected = -1;
	for (const auto &entry : choices) {
		if (entry.matches(selection.scene)) {
			selected = sceneBox->count();
			selection.scene = entry;
		}
		sceneBox->addItem(entry.name, entry.uuid);
	}
	sceneBox->setPlaceholderText(selection.scene.name.isEmpty() ? "Select a scene" : selection.scene.name + " (missing)");
	sceneBox->setCurrentIndex(selected);
	sceneBox->setToolTip("Scene • " + selection.scene.name);
	QString error;
	OBSSource source;
	if (!video.valid())
		error = video.error.isEmpty() ? QString("OBS profile missing. Pick a profile to resume.") : video.error;
	else if (selected >= 0)
		source = dock.library.resolve(selection, error);
	else
		error = "Scene unavailable. Pick another scene to resume.";
	OBSSourceAutoRelease previous = obs_view_get_source(view, 0);
	if (source.Get() != previous.Get())
		obs_view_set_source(view, 0, source);
	available = source && view && video.valid();
	if (!available && live())
		output->stop();
	if (available && output) {
		const bool listed = output->list(video, setup.cameraHeight, error);
		if (restart) {
			lastFrames = 0;
			idleSeconds = 0;
			if (!listed || !output->start(view, video, setup.cameraHeight, error))
				output->stop();
		}
	}
	updateProjectors();
	if (dock.ready && !dock.ownsCameras && available)
		error = "Use the first writable OBS MAX window to control cameras.";
	showError(error);
	updateState();
}

void Panel::chooseProfile(int index)
{
	if (index < 0 || dock.unloading)
		return;
	const auto folder = profileBox->itemData(index).toString();
	if (folder == setup.profile)
		return;
	const auto next = dock.findProfile(folder);
	if (setup.caption == video.name)
		setup.caption = dock.freeName(next.name, setup.id);
	setup.profile = folder;
	refresh();
	dock.updateCameraPickers();
	dock.persist();
}

void Panel::chooseCollection(int index)
{
	auto &selection = setup.selection;
	if (index < 0 || dock.unloading)
		return;
	const QString name = collectionBox->itemText(index);
	if (name == selection.collection)
		return;
	const auto choices = dock.library.scenes(name);
	selection = {name, choices.isEmpty() ? SceneChoice{} : choices.first()};
	refresh();
	dock.persist();
}

void Panel::chooseScene(int index)
{
	auto &selection = setup.selection;
	if (index < 0 || dock.unloading)
		return;
	selection.scene = {sceneBox->itemText(index), sceneBox->itemData(index).toString()};
	refresh();
	dock.persist();
}

bool Panel::eventFilter(QObject *object, QEvent *event)
{
	if (object == preview && event->type() == QEvent::MouseButtonDblClick &&
	    static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
		openProjector(-1);
		return true;
	}
	return QFrame::eventFilter(object, event);
}

void Panel::addProjectorActions(QMenu *menu)
{
	auto *window = menu->addAction("Windowed Projector", this, [this] { openProjector(-1); });
	window->setObjectName("maxWindowed");
	auto *fullscreen = menu->addMenu("Fullscreen Projector");
	fullscreen->setObjectName("maxFullscreen");
	connect(menu, &QMenu::aboutToShow, this, [this, window, fullscreen] {
		window->setEnabled(available && !dock.unloading);
		fullscreen->setEnabled(available && !dock.unloading && !QGuiApplication::screens().isEmpty());
	});
	connect(fullscreen, &QMenu::aboutToShow, this, [this, fullscreen] {
		fullscreen->clear();
		const auto names = OBSBasic::GetProjectorMenuMonitorsFormatted();
		const auto screens = QGuiApplication::screens();
		for (int i = 0; i < names.size() && i < screens.size(); ++i) {
			const QPointer<QScreen> screen = screens.at(i);
			fullscreen->addAction(names.at(i), this, [this, screen] {
				const int current = QGuiApplication::screens().indexOf(screen.data());
				if (screen && current >= 0)
					openProjector(current);
				else
					dock.showMessage("That display was disconnected. Choose another monitor.", true);
			});
		}
	});
}

void Panel::openProjector(int monitor)
{
	if (!available || dock.unloading || monitor < -1 || monitor >= QGuiApplication::screens().size())
		return;
	if (monitor >= 0 && config_get_bool(App()->GetUserConfig(), "BasicWindow", "CloseExistingProjectors")) {
		for (auto *panel : dock.panels)
			for (auto &other : panel->projectors)
				if (other && other->GetMonitor() == monitor)
					other->close();
	}
	auto *projector = new OBSProjector(nullptr, nullptr, monitor, ProjectorType::MaxPreview, this);
	projector->setObjectName("maxProjectorWindow");
	projectors.append(projector);
	updateProjectors();
}

void Panel::updateProjectors()
{
	projectors.removeIf([](const QPointer<OBSProjector> &window) { return window.isNull(); });
	for (auto &window : projectors)
		window->setWindowTitle("OBS MAX • " + setup.caption + " — " +
				       (available ? setup.selection.scene.name : "Preview unavailable"));
}

void Panel::toggleCamera()
{
	auto *output = camera();
	if (dock.unloading || !dock.ownsCameras)
		return;
	if (!output) {
		if (!dock.cameraCount)
			dock.cameraSettings();
		else {
			cameraBox->setFocus(Qt::OtherFocusReason);
			cameraBox->showPopup();
		}
		return;
	}
	if (live()) {
		output->stop();
	} else if (available) {
		QString error;
		if (!output->start(view, video, setup.cameraHeight, error)) {
			showError(error);
			return;
		}
		lastFrames = 0;
		idleSeconds = 0;
	}
	if (available)
		showError({});
	dock.updateCameraPickers();
}

void Panel::poll()
{
	if (!live())
		return;
	const auto count = camera()->frames();
	idleSeconds = count == lastFrames ? idleSeconds + 1 : 0;
	lastFrames = count;
	updateState();
}

void Panel::updateState()
{
	const bool active = live();
	const bool stalled = active && idleSeconds >= 3;
	const bool sending = active && camera()->frames() && !stalled && available;
	const QString state = !active ? "Off" : !available ? "Missing" : stalled ? "Stalled" : sending ? "Live" : "Starting";
	if (status->text() != state || status->styleSheet().isEmpty()) {
		status->setText(state);
		status->setStyleSheet(sending ? "color: #56e4b0; font-weight: 600;" :
					      active ? "color: #ffc274;" : "color: #b6becc;");
	}
	cameraButton->setText(active ? "Stop Camera" : camera() ? "Start Camera" :
			      dock.cameraCount ? "Choose Camera" : "Add Cameras");
	cameraButton->setEnabled(active || (dock.ownsCameras && (available || !camera())));
	cameraButton->setToolTip(active ? "Stop video on " + cameraName() + " and keep it listed" :
		camera() ? "Send this preview to " + cameraName() :
		dock.cameraCount ? "Choose a virtual camera for this preview" : "Set the number of cameras in OBS MAX Settings");
	projectButton->setEnabled(available);
	if (cameraButton->property("live").toBool() != active) {
		cameraButton->setProperty("live", active);
		cameraButton->style()->unpolish(cameraButton);
		cameraButton->style()->polish(cameraButton);
	}
}

void Panel::showError(const QString &text)
{
	issue->setText(text);
	issue->setVisible(!text.isEmpty());
}
} // namespace OBSMax
