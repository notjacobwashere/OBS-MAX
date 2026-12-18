// SPDX-License-Identifier: GPL-2.0-or-later
// Test builds only. Runs in a disposable, explicitly marked portable fixture.
// No HTTP, sockets, scripting, user files or unrestricted commands.
#include "MaxPanel.hpp"
#include "MaxStorage.hpp"
#include <widgets/OBSBasic.hpp>
#include <widgets/OBSQTDisplay.hpp>
#include <widgets/OBSProjector.hpp>
#include <settings/OBSBasicSettings.hpp>
#include <components/SourceTree.hpp>
#include <models/SceneCollection.hpp>
#include <QApplication>
#include <QAbstractItemView>
#include <QDialog>
#include <QEventLoop>
#include <QDialogButtonBox>
#include <QMenu>
#include <QMessageBox>
#include <QToolButton>
#include <QComboBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QKeyEvent>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QSpinBox>
#include <QTableWidget>
#include <QScreen>
#include <QTimer>
#include <windows.h>

namespace OBSMax {
class SmokeTest : public QObject {
	Dock &dock;
	OBSBasic *window;
	QTimer clock;
	QDir dir;
	int idle = 0;
	bool busy = false;

	void snapshot(int number, QWidget *target = nullptr)
	{
		// Print only the test window, including its native D3D child displays.
		auto handle = reinterpret_cast<HWND>((target ? target : window)->winId());
		RECT client{};
		GetClientRect(handle, &client);
		HDC display = GetDC(handle);
		HDC temp = CreateCompatibleDC(display);
		HBITMAP image = CreateCompatibleBitmap(display, client.right, client.bottom);
		auto old = SelectObject(temp, image);
		bool ok = PrintWindow(handle, temp, PW_CLIENTONLY | 2);
		SelectObject(temp, old);
		if (ok)
			QImage::fromHBITMAP(image).save(dir.filePath(QString("display-%1.png").arg(number)));
		DeleteObject(image);
		DeleteDC(temp);
		ReleaseDC(handle, display);
	}

	int findRow(const QString &name)
	{
		auto *tree = window->ui->sources;
		for (int i = 0; i < tree->model()->rowCount(); ++i)
			if (QString::fromUtf8(obs_source_get_name(obs_sceneitem_get_source(tree->Get(i)))) == name)
				return i;
		return -1;
	}

	QString folders(const QJsonObject &cmd)
	{
		auto *tree = window->ui->sources;
		auto scene = window->GetCurrentScene();
		const auto name = cmd["cmd"].toString().mid(5);
		const auto arg = cmd["arg"].toString();
		int row = findRow(arg);
		OBSSceneItem target = row >= 0 ? tree->Get(row) : OBSSceneItem();
		if (name == "undo") {
			window->undo_s.undo();
		} else if (name == "redo") {
			window->undo_s.redo();
		} else if (name == "select") {
			tree->selectionModel()->clearSelection();
			for (const auto &entry : cmd["selected"].toArray()) {
				int index = findRow(entry.toString());
				if (index < 0)
					return "Row missing " + entry.toString();
				tree->selectionModel()->select(tree->model()->index(index, 0), QItemSelectionModel::Select);
			}
		} else if (name == "rename") {
			for (auto *editor : tree->findChildren<QLineEdit *>()) {
				if (editor->isVisible()) {
					editor->setText(arg);
					QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
					QApplication::sendEvent(editor, &enter);
					return {};
				}
			}
			return "No open group name field";
		} else if (name == "group") {
			if (!tree->MultipleBaseSelected())
				return "Cannot group";
			tree->GroupSelectedItems();
		} else if (name == "ungroup") {
			tree->UngroupSelectedGroups();
		} else if (name == "add") {
			tree->AddSubgroup();
		} else if (name == "out") {
			tree->MoveOutOfGroup();
		} else if (name == "move") {
			if (!arg.isEmpty() && !target)
				return "Missing destination";
			if (!tree->MoveSelection(target, nullptr, true))
				return "Rejected move";
		} else if (!target) {
			return "Missing source " + arg;
		} else if (name == "collapse") {
			auto *toggle = tree->GetItemWidget(row)->findChild<QCheckBox *>("sourceGroupToggle");
			if (!toggle)
				return "Not a group";
			toggle->click();
		} else if (name == "toggle") {
			obs_sceneitem_set_visible(target, !obs_sceneitem_visible(target));
		} else if (name == "position") {
			vec2 pos{};
			vec2_set(&pos, float(cmd["x"].toInt()), float(cmd["y"].toInt()));
			obs_sceneitem_set_pos(target, &pos);
		} else if (name == "scale") {
			vec2 scale{};
			vec2_set(&scale, float(cmd["x"].toDouble()), float(cmd["y"].toDouble()));
			obs_sceneitem_set_scale(target, &scale);
		} else if (name == "remove") {
			obs_sceneitem_remove(target);
		} else {
			return "Unknown tree action";
		}
		return {};
	}

	QString previewAction(const QJsonObject &cmd)
	{
		const auto action = cmd["cmd"].toString();
		auto *panel = dock.panels.value(cmd["panel"].toInt());
		if (!panel && action == "preview.edit")
			return "Missing panel";
		QString result = "Dialog was not shown";
		QTimer timer;
		timer.setSingleShot(true);
		connect(&timer, &QTimer::timeout, this, [&] {
			auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
			if (!dialog)
				return;
			if (dialog->objectName() != "maxPreviewDialog") {
				dialog->reject();
				return;
			}
			auto *profile = dialog->findChild<QComboBox *>("previewProfile");
			auto *name = dialog->findChild<QLineEdit *>("previewName");
			auto *camera = dialog->findChild<QComboBox *>("cameraNumber");
			auto *collection = dialog->findChild<QComboBox *>("startCollection");
			auto *scene = dialog->findChild<QComboBox *>("startScene");
			auto *size = dialog->findChild<QComboBox *>("cameraSize");
			result.clear();
			if (cmd.contains("locked") && (camera->isEnabled() == cmd["locked"].toBool() ||
						       size->isEnabled() == cmd["locked"].toBool())) {
				result = "Unexpected profile field state";
				dialog->reject();
				return;
			}
			if (cmd.contains("profile"))
				profile->setCurrentIndex(profile->findText(cmd["profile"].toString()));
			if (cmd.contains("title")) {
				name->selectAll();
				name->insert(cmd["title"].toString());
			}
			if (cmd.contains("slot") && camera->isEnabled()) {
				const int choice = camera->findData(cmd["slot"].toInt());
				if (choice < 0) {
					result = "Camera unavailable";
					dialog->reject();
					return;
				}
				camera->setCurrentIndex(choice);
			}
			if (cmd.contains("collection"))
				collection->setCurrentIndex(collection->findText(cmd["collection"].toString()));
			if (cmd.contains("scene"))
				scene->setCurrentIndex(scene->findText(cmd["scene"].toString()));
			if (cmd.contains("height") && size->isEnabled())
				size->setCurrentIndex(size->findData(cmd["height"].toInt()));
			auto *buttons = dialog->findChild<QDialogButtonBox *>();
			buttons->button(cmd["cancel"].toBool() ? QDialogButtonBox::Cancel : QDialogButtonBox::Ok)->click();
			if (dialog->isVisible()) {
				result = dialog->findChild<QLabel *>("previewWarning")->text();
				dialog->reject();
			}
		});
		timer.start(70);
		if (action == "preview.create")
			dock.findChild<QPushButton *>("maxNew")->click();
		else if (action == "preview.edit")
			dock.editPreview(panel);
		return result;
	}

	QString routingAction(const QJsonObject &cmd, Panel *panel)
	{
		const bool settings = cmd["cmd"] == "settings";
		QTimer timer;
		timer.setSingleShot(true);
		QString error;
		bool handled = false;
		connect(&timer, &QTimer::timeout, this, [&] {
			auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
			if (!dialog)
				return;
			if (settings && dialog->objectName() == "maxCameraSettings") {
				handled = true;
				auto *count = dialog->findChild<QSpinBox *>("maxCameraCount");
				auto *keep = dialog->findChild<QCheckBox *>("maxKeepListed");
				auto *buttons = dialog->findChild<QDialogButtonBox *>();
				auto *table = dialog->findChild<QTableWidget *>("maxCameraAssignments");
				if (cmd.contains("count"))
					count->setValue(cmd["count"].toInt());
				if (cmd.contains("keep"))
					keep->setChecked(cmd["keep"].toBool());
				if (cmd["defaults"].toBool())
					buttons->button(QDialogButtonBox::RestoreDefaults)->click();
				if (count->value() != table->rowCount())
					error = "Wrong count in assignment table";
				if (cmd["snapshot"].toBool())
					dialog->grab().save(dir.filePath("camera-settings.png"));
				buttons->button(cmd["cancel"].toBool() ? QDialogButtonBox::Cancel : QDialogButtonBox::Save)->click();
				if (dialog->isVisible()) {
					error = dialog->findChild<QLabel *>("maxCountWarning")->text();
					dialog->reject();
				}
			} else if (auto *confirm = qobject_cast<QMessageBox *>(dialog);
				   confirm && confirm->objectName() == "maxLiveSwitch") {
				handled = true;
				if (cmd["snapshot"].toBool())
					confirm->grab().save(dir.filePath("camera-switch.png"));
				confirm->button(cmd["confirm"].toBool() ? QMessageBox::Yes : QMessageBox::Cancel)->click();
			} else {
				error = "Unexpected dialog";
				dialog->reject();
			}
		});
		timer.start(70);
		if (settings) {
			if (cmd["fromEmpty"].toBool() && panel && !dock.cameraCount)
				panel->cameraButton->click();
			else
				dock.settingsButton->click();
		} else if (panel) {
			const int index = panel->cameraBox->findData(cmd["slot"].toInt());
			if (index < 0 || !panel->cameraBox->isEnabled())
				return "Missing camera option";
			panel->cameraBox->setCurrentIndex(index);
			panel->cameraBox->activated(index);
		} else {
			return "Missing panel";
		}
		if ((settings || cmd.contains("confirm")) && !handled)
			return "Expected confirmation was not shown";
		return error;
	}

	void reply(int number, QString error = {})
	{
		QJsonArray panels;
		for (auto *p : dock.panels) {
			auto value = p->json();
			value["device"] = p->cameraName();
			value["height"] = p->setup.cameraHeight;
			value["profileName"] = p->profileBox->currentText();
			value["video"] = p->format->text();
			auto *output = p->camera();
			value["listed"] = output && output->listed();
			value["clsid"] = output ? output->deviceId().toString().toUpper() : QString();
			value["frames"] = output ? qint64(output->frames()) : 0;
			value["cameraEnabled"] = p->cameraButton->isEnabled();
			value["cameraAction"] = p->cameraButton->text();
			value["cameraText"] = p->cameraBox->currentText();
			value["active"] = p->live();
			value["available"] = p->available;
			value["issue"] = p->issue->text();
			value["title"] = p->title->text();
			value["status"] = p->status->text();
			value["preview"] = p->preview->GetDisplay() != nullptr;
			value["oldControls"] = p->findChild<QPushButton *>("maxEdit") != nullptr ||
					       p->findChild<QPushButton *>("maxDuplicate") != nullptr;
			value["canProject"] = p->projectButton->isEnabled();
			QJsonArray projectors;
			for (auto &projector : p->projectors)
				if (projector)
					projectors.append(QJsonObject{{"title", projector->windowTitle()},
								 {"full", projector->isFullScreen()},
								 {"display", projector->GetDisplay() != nullptr},
								 {"monitor", projector->GetMonitor()},
								 {"w", projector->width()}, {"h", projector->height()}});
			value["projectors"] = projectors;
			value["sceneText"] = p->sceneBox->currentText();
			value["collectionText"] = p->collectionBox->currentText();
			OBSSourceAutoRelease src = obs_view_get_source(p->view, 0);
			if (src) {
				value["cx"] = int(obs_source_get_width(src));
				value["cy"] = int(obs_source_get_height(src));
				value["source"] = QString::fromUtf8(obs_source_get_uuid(src));
				QJsonArray media;
				obs_source_enum_active_tree(src, [](obs_source_t *, obs_source_t *child, void *data) {
					if (!(obs_source_get_output_flags(child) & OBS_SOURCE_CONTROLLABLE_MEDIA))
						return;
					auto &entries = *static_cast<QJsonArray *>(data);
					entries.append(QJsonObject{
						{"name", QString::fromUtf8(obs_source_get_name(child))},
						{"playing", obs_source_media_get_state(child) == OBS_MEDIA_STATE_PLAYING},
						{"time", qint64(obs_source_media_get_time(child))},
						{"active", obs_source_active(child)},
						{"program", obs_source_program_active(child)}});
				}, &media);
				value["media"] = media;
			}
			panels.append(value);
		}
		QJsonArray devices;
		for (int n = 1; n <= dock.cameraCount; ++n) {
			auto *camera = dock.cameraAt(n);
			if (camera)
				devices.append(QJsonObject{{"device", VirtualCamera::name(n)}, {"active", camera->running()},
							{"listed", camera->listed()}, {"clsid", camera->deviceId().toString().toUpper()}});
		}
		QJsonArray rows;
		auto *tree = window->ui->sources;
		for (int i = 0; i < tree->model()->rowCount(); ++i) {
			auto item = tree->Get(i);
			auto *src = obs_sceneitem_get_source(item);
			vec2 pos{};
			obs_sceneitem_get_pos(item, &pos);
			auto *parent = obs_sceneitem_get_scene(item);
			rows.append(QJsonObject{{"name", QString::fromUtf8(obs_source_get_name(src))},
						{"group", obs_sceneitem_is_group(item)}, {"visible", obs_sceneitem_visible(item)},
						{"parent", QString::fromUtf8(obs_source_get_name(obs_scene_get_source(parent)))},
						{"x", double(pos.x)}, {"y", double(pos.y)}, {"selected", obs_sceneitem_selected(item)}});
		}
		QStringList names;
		for (const auto &profile : dock.profiles)
			names.append(profile.name);
		obs_video_info video{};
		obs_get_video_info(&video);
		const QJsonObject result{{"n", number}, {"shared", Storage::shared()}, {"recovery", Storage::usingRecovery()},
					 {"renderFps", obs_get_active_fps()}, {"renderTimeNs", qint64(obs_get_average_frame_time_ns())},
					 {"renderFrames", qint64(obs_get_total_frames())}, {"renderLag", qint64(obs_get_lagged_frames())},
					 {"message", dock.message->text()}, {"videoLocked", obs_video_active_except_fitted_views()},
					 {"editorW", int(video.base_width)}, {"editorH", int(video.base_height)},
					 {"outW", int(video.output_width)}, {"outH", int(video.output_height)},
					 {"studio", window->IsPreviewProgramMode()},
					 {"previewEnabled", window->previewEnabled},
					 {"companion", Storage::companion()}, {"library", dock.libraryStatus->text()},
					 {"profileNames", QJsonArray::fromStringList(names)}, {"pinned", dock.keepListed},
					 {"devices", devices}, {"cameraCount", dock.cameraCount}, {"ownsCameras", dock.ownsCameras},
					 {"editorProfile", QString::fromStdString(window->GetCurrentProfile().name)}, {"error", error}, {"panels", panels},
					 {"profiles", int(dock.profiles.size())}, {"rows", rows}, {"writable", dock.writable},
					 {"main", dock.library.current().json()}, {"collections", QJsonArray::fromStringList(dock.library.collections())}};
		QSaveFile file(dir.filePath("reply.json"));
		if (file.open(QIODevice::WriteOnly)) {
			file.write(QJsonDocument(result).toJson(QJsonDocument::Compact));
			file.commit();
		}
	}

	void close()
	{
		clock.stop();
		for (auto *p : dock.panels)
			if (p->live())
				p->toggleCamera();
		QTimer::singleShot(50, window, &QWidget::close);
	}

	void tick()
	{
		if (busy)
			return;
		QFile file(dir.filePath("request.json"));
		if (!file.open(QIODevice::ReadOnly)) {
			if (++idle > 4500)
				close();
			return;
		}
		busy = true;
		idle = 0;
		const auto cmd = QJsonDocument::fromJson(file.readAll()).object();
		file.close();
		file.remove();
		QString error;
		const auto name = cmd["cmd"].toString();
		const auto argument = cmd["arg"].toString();
		const auto number = cmd["n"].toInt();
		auto *p = dock.panels.value(cmd["panel"].toInt());
		if (name == "exit") {
			reply(number);
			close();
			return;
		} else if (name == "status") {
			// No operation. The reply snapshots the actual GUI and obs_view.
		} else if (name.startsWith("tree.")) {
			error = folders(cmd);
		} else if (name.startsWith("preview.")) {
			error = previewAction(cmd);
		} else if (name == "library.reload") {
			dock.reloadLibrary();
		} else if (name == "video.settings") {
			// Exercise the actual Video tab controls and Apply path.
			OBSBasicSettings dialog(window);
			auto *base = dialog.findChild<QComboBox *>("baseResolution");
			auto *out = dialog.findChild<QComboBox *>("outputResolution");
			auto *box = dialog.findChild<QDialogButtonBox *>("buttonBox");
			if (!base || !out || !box || !base->isEnabled() || !out->isEnabled() || !out->isEditable()) {
				error = "Settings > Video is locked";
			} else {
				if (cmd.contains("canvas"))
					base->setEditText(cmd["canvas"].toString());
				if (cmd.contains("fps")) {
					dialog.findChild<QComboBox *>("fpsType")->setCurrentIndex(0);
					auto *fps = dialog.findChild<QComboBox *>("fpsCommon");
					fps->setCurrentIndex(fps->findText(cmd["fps"].toString()));
				}
				out->setEditText(argument);
				auto *apply = box->button(QDialogButtonBox::Apply);
				if (!apply || !apply->isEnabled())
					error = "Apply is disabled";
				else
					apply->click();
			}
		} else if (name == "editor.studio") {
			window->SetPreviewProgramMode(cmd["value"].toBool());
		} else if (name == "editor.hide") {
			window->DisablePreview();
		} else if (name == "editor.profile") {
			obs_frontend_set_current_profile(argument.toUtf8().constData());
		} else if (name == "profile.import") {
			importProfileFolder(dir.filePath("export"), error);
			dock.reloadLibrary();
		} else if (name == "repair") {
			dock.repairCameras();
		} else if (name == "settings" || name == "route") {
			error = routingAction(cmd, p);
		} else if (name == "stopAll") {
			dock.tools->aboutToShow();
			dock.stopAll->trigger();
		} else if (name == "snapshot") {
			window->grab().save(dir.filePath(QString("ui-%1.png").arg(number)));
			snapshot(number);
		} else if (name == "resize") {
			window->showNormal();
			window->resize(cmd["width"].toInt(), cmd["height"].toInt());
			window->resizeDocks({&dock}, {cmd["dock"].toInt()}, Qt::Horizontal);
		} else if (name == "save") {
			window->SaveProjectNow();
			dock.persist();
		} else if (name == "import") {
			dock.importCollection(dir.filePath(argument == "invalid" ? "invalid.json" : "import.json"), error);
			dock.refresh();
		} else if (name == "renameCollection") {
			window->SetupRenameSceneCollection(argument.toStdString());
		} else if (name == "setColor") {
			OBSSourceAutoRelease source = obs_get_source_by_name("Background");
			if (source && strcmp(obs_source_get_id(source), "color_source_v3") == 0) {
				OBSDataAutoRelease data = obs_data_create();
				obs_data_set_int(data, "color", argument.toULongLong(nullptr, 16));
				obs_source_update(source, data);
			} else {
				error = "Missing color input";
			}
		} else if (name == "renameScene") {
			auto source = window->GetCurrentSceneSource();
			obs_source_set_name(source, argument.toUtf8().constData());
			window->OnEvent(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		} else if (!p) {
			error = "Missing panel";
		} else if (name == "duplicate") {
			auto setup = p->setup;
			setup.id = QUuid::createUuid();
			setup.cameraNumber = dock.freeCamera();
			dock.addPanel(setup);
		} else if (name == "option") {
			error = "Missing panel option";
			for (auto *action : p->findChild<QToolButton *>("maxOptions")->menu()->actions())
				if (action->text().startsWith(argument)) {
					action->trigger();
					error.clear();
					break;
				}
		} else if (name == "close") {
			dock.removePanel(p);
		} else if (name == "edit") {
			// Drive the native editor independently of the preview widgets.
			const auto setup = p->setup;
			auto profile = window->GetProfileByDirectoryName(setup.profile.toStdString());
			auto collection = window->GetSceneCollectionByName(setup.selection.collection.toStdString());
			if (!profile || !collection) {
				error = "Unknown editor fixture";
			} else {
				if (window->GetCurrentProfile().name != profile->name) {
					window->OnEvent(OBS_FRONTEND_EVENT_PROFILE_CHANGING);
					window->ActivateProfile(*profile, true);
				}
				if (dock.library.activeCollection() != setup.selection.collection) {
					window->OnEvent(OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING);
					window->ActivateSceneCollection(*collection);
				}
				if (!window->IsPreviewProgramMode() && !window->previewEnabled)
					window->EnablePreview();
				auto source = dock.library.resolve(setup.selection, error);
				if (source)
					window->SetCurrentScene(source, true);
				dock.refresh();
			}
		} else if (name.startsWith("projector.")) {
			auto *menu = p->projectButton->menu();
			auto *fullscreen = menu->findChild<QMenu *>("maxFullscreen");
			auto *projector = p->projectors.value(cmd["index"].toInt()).data();
			if (name == "projector.window") {
				auto *action = menu->findChild<QAction *>("maxWindowed");
				if (!action)
					error = "Missing windowed projector";
				else
					action->trigger();
			} else if (name == "projector.full" && fullscreen) {
				fullscreen->aboutToShow();
				if (fullscreen->actions().empty())
					error = "No monitor available";
				else
					fullscreen->actions().first()->trigger();
			} else if (name == "projector.double") {
				QMouseEvent dbl(QEvent::MouseButtonDblClick, QPointF(3, 3), QPointF(3, 3),
						Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
				QApplication::sendEvent(p->preview, &dbl);
			} else if (!projector) {
				error = "Missing projector";
			} else if (name == "projector.snap") {
				snapshot(number, projector);
			} else if (name == "projector.fit") {
				QMetaObject::invokeMethod(projector, "ResizeToContent");
			} else if (name == "projector.escape") {
				QMetaObject::invokeMethod(projector, "EscapeTriggered");
			} else if (name == "projector.close") {
				projector->close();
			} else {
				error = "Unknown projector action";
			}
		} else if (name == "camera") {
			if (!p->setup.cameraNumber && !dock.cameraCount) {
				reply(number, "Use settings with fromEmpty to configure cameras");
				busy = false;
				return;
			}
			p->cameraButton->click();
			if (!p->setup.cameraNumber && dock.cameraCount) {
				// Allow Qt's animated native popup to finish opening.
				QEventLoop loop;
				QTimer::singleShot(350, &loop, &QEventLoop::quit);
				loop.exec();
				if (!p->cameraBox->view()->isVisible())
					error = "Camera dropdown was not opened";
				else
					p->cameraBox->view()->window()->grab().save(dir.filePath("camera-dropdown.png"));
				p->cameraBox->hidePopup();
			}
		} else if (name == "scene" || name == "collection" || name == "profile") {
			QComboBox *box = name == "profile" ? p->profileBox : name == "scene" ? p->sceneBox : p->collectionBox;
			const int index = box->findText(argument);
			if (index < 0)
				error = "Choice missing " + argument;
			else {
				box->setCurrentIndex(index);
				box->activated(index);
			}
		} else {
			error = "Unknown test request";
		}
		reply(number, error);
		busy = false;
	}

public:
	explicit SmokeTest(Dock &owner)
		: QObject(&owner),
		  dock(owner),
		  window(owner.main),
		  dir(QCoreApplication::applicationDirPath() + "/../../fixture")
	{
		if (!dir.exists("obs-max-test.flag") || dock.library.activeCollection().isEmpty())
			return;
		connect(&clock, &QTimer::timeout, this, &SmokeTest::tick);
		clock.start(40);
		reply(0);
	}
};

void enableSmokeTest(Dock &dock)
{
	if (QCoreApplication::arguments().contains("--obs-max-test"))
		new SmokeTest(dock);
}
} // namespace OBSMax
