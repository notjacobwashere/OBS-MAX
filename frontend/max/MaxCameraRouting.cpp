// SPDX-License-Identifier: GPL-2.0-or-later
#include "MaxDock.hpp"
#include "MaxPanel.hpp"
#include "MaxStartup.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QToolButton>
#include <QVBoxLayout>

namespace OBSMax {
namespace {
QLabel *note(const QString &text)
{
	auto *label = new QLabel(text);
	label->setTextFormat(Qt::PlainText);
	label->setWordWrap(true);
	label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	return label;
}

QString listHelp()
{
	return "If the camera list in Discord is out of date, press Ctrl+R in Discord. Voice may briefly reconnect.";
}

} // namespace

VirtualCamera *Dock::cameraAt(int number) const
{
	if (!ownsCameras || number < 1 || number > int(cameras.size()))
		return nullptr;
	return cameras[number - 1].get();
}

Panel *Dock::assignedPanel(int number) const
{
	if (number > 0)
		for (auto *panel : panels)
			if (panel->setup.cameraNumber == number)
				return panel;
	return nullptr;
}

int Dock::freeCamera() const
{
	for (int n = 1; n <= cameraCount; ++n)
		if (!assignedPanel(n))
			return n;
	return 0;
}

bool Dock::listCamera(int number, QString &error, bool repair)
{
	auto *camera = cameraAt(number);
	if (!camera) {
		error = "Another window controls the camera list.";
		return false;
	}
	const auto *panel = assignedPanel(number);
	if (panel && panel->video.valid())
		return camera->list(panel->video, panel->setup.cameraHeight, error, repair);
	return camera->listIdle(error, repair);
}

void Dock::initializeCameras()
{
	// A second copy can still preview scenes but must never repoint a
	// camera in another window, even when it has a separate layout file.
	ownsCameras = writable && controller.claim();
	if (!ownsCameras)
		return;
	for (int n = 1; n <= cameraCount; ++n) {
		cameras.emplace_back(std::make_unique<VirtualCamera>(n));
		QString error;
		if (!listCamera(n, error))
			showMessage(VirtualCamera::name(n) + " — " + error, true);
	}
	// Keep restored numbers continuously registered. Sweep only orphaned
	// entries after every active camera has taken its producer claim.
	VirtualCamera::recoverInterruptedCameras();
}

void Dock::updateCameraPickers()
{
	settingsButton->setToolTip(QString("OBS MAX Settings • %1 virtual camera%2")
					   .arg(cameraCount).arg(cameraCount == 1 ? "" : "s"));
	for (auto *panel : panels)
		panel->updateCameraPicker();
}

bool Dock::setCameraCount(int count, QString &error)
{
	if (!ready || unloading || !ownsCameras || count < 0 || count > VirtualCamera::MaxCount) {
		error = "Use the first writable OBS MAX window to manage cameras.";
		return false;
	}
	for (int n = count + 1; n <= cameraCount; ++n) {
		if (cameraAt(n)->running()) {
			error = "Stop " + VirtualCamera::name(n) + " before removing it.";
			return false;
		}
	}
	for (int n = cameraCount + 1; n <= count; ++n) {
		cameras.emplace_back(std::make_unique<VirtualCamera>(n));
		if (!listCamera(n, error)) {
			cameras.resize(cameraCount);
			return false;
		}
	}
	for (auto *panel : panels)
		if (panel->setup.cameraNumber > count)
			panel->setup.cameraNumber = 0;
	// Removing high numbers never restarts or reassigns lower cameras.
	cameras.resize(count);
	cameraCount = count;
	updateCameraPickers();
	return true;
}

void Dock::assignCamera(Panel *panel, int target)
{
	if (!ready || unloading || !ownsCameras || !panels.contains(panel) || target < 0 || target > cameraCount)
		return;
	const int original = panel->setup.cameraNumber;
	if (target == original)
		return;
	auto *other = assignedPanel(target);
	const bool wasLive = panel->live();
	const bool otherLive = other && other->live();
	// The chosen preview takes the target number. Moving a live preview
	// must never put an unrelated idle preview on the old live output.
	// If both were live, both numbers keep sending after the swap.
	const bool sendHere = target > 0 && (wasLive || otherLive);
	const bool sendOther = wasLive && otherLive;
	if ((sendHere && !panel->available) || (sendOther && !other->available)) {
		showMessage("Choose an available scene for each new live feed or stop the camera first.", true);
		return;
	}
	const auto describe = [](int number, const Panel *source, bool live) -> QString {
		if (!number)
			return {};
		return VirtualCamera::name(number) + "  →  " + (source ? source->setup.caption : QString("Unassigned")) +
		       (live ? " (live)" : " (off)");
	};
	QStringList changes;
	if (target)
		changes << describe(target, panel, sendHere);
	if (original)
		changes << describe(original, other, sendOther);
	if (wasLive || otherLive) {
		QMessageBox confirm(QMessageBox::Question, "Change live video?",
				   "People using these cameras will see the change immediately.\n\n" +
					   changes.join("\n"), QMessageBox::Yes | QMessageBox::Cancel, this);
		confirm.setObjectName("maxLiveSwitch");
		confirm.setTextFormat(Qt::PlainText);
		confirm.setDefaultButton(QMessageBox::Cancel);
		confirm.button(QMessageBox::Yes)->setText(target ? "Switch" : "Stop and unassign");
		if (confirm.exec() != QMessageBox::Yes || !ready || unloading || !panels.contains(panel) ||
		    panel->setup.cameraNumber != original || assignedPanel(target) != other ||
		    panel->live() != wasLive || (other && other->live() != otherLive))
			return;
	}

	auto apply = [&](int here, int there, bool onHere, bool onThere, QString &error) {
		if (panel->live())
			panel->camera()->stop();
		if (other && other->live())
			other->camera()->stop();
		panel->setup.cameraNumber = here;
		if (other)
			other->setup.cameraNumber = there;
		auto route = [&](Panel *p, bool start) {
			if (!p || !p->camera())
				return true;
			if (!listCamera(p->setup.cameraNumber, error))
				return false;
			if (start) {
				p->lastFrames = 0;
				p->idleSeconds = 0;
				if (!p->available || !p->camera()->start(p->view, p->video, p->setup.cameraHeight, error))
					return false;
			}
			if (p->available)
				p->showError({});
			return true;
		};
		return route(panel, onHere) && route(other, onThere);
	};
	QString error;
	if (!apply(target, original, sendHere, sendOther, error)) {
		QString restoreError;
		const bool restored = apply(original, target, wasLive, otherLive, restoreError);
		showMessage("Could not switch cameras. " + error +
				    (restored ? " Previous assignment restored." : " Check camera status. " + restoreError), true);
	} else if (other) {
		showMessage(changes.join("\n") + (original ? "" : "\n" + other->setup.caption + " now has no camera."));
	}
	updateCameraPickers();
	persist();
}

void Dock::cameraSettings()
{
	if (!ready || unloading)
		return;
	if (!ownsCameras) {
		showMessage("Open OBS MAX Settings in the first writable MAX window.", true);
		return;
	}
	QDialog dialog(this);
	dialog.setObjectName("maxCameraSettings");
	dialog.setWindowTitle("OBS MAX Settings");
	dialog.setMinimumWidth(465);
	auto *layout = new QVBoxLayout(&dialog);
	layout->setSpacing(12);
	QSettings startup(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"),
			  QSettings::Registry64Format);
	const auto previousStartup = startup.value(Startup::valueName);
	const bool wasEnabled = previousStartup.isValid();
	const auto command = Startup::command(QCoreApplication::applicationDirPath(), QCoreApplication::arguments());
	auto *startWithWindows = new QCheckBox("Start OBS MAX when I sign in to Windows");
	startWithWindows->setObjectName("maxStartWithWindows");
	startWithWindows->setChecked(wasEnabled);
	layout->addWidget(startWithWindows);
	if (wasEnabled && previousStartup.toString().compare(command, Qt::CaseInsensitive) != 0)
		layout->addWidget(note("Windows is set to start another copy of MAX. Turn this off and save before enabling it for this copy."));
	auto *heading = new QLabel("Virtual cameras");
	heading->setStyleSheet("font-weight: 600; font-size: 17px;");
	layout->addWidget(heading);
	auto *count = new QSpinBox;
	count->setObjectName("maxCameraCount");
	count->setAccessibleName("Number of virtual cameras");
	count->setRange(0, VirtualCamera::MaxCount);
	count->setValue(cameraCount);
	count->setMinimumWidth(95);
	auto *form = new QFormLayout;
	form->addRow("Number of cameras (0–32)", count);
	layout->addLayout(form);
	layout->addWidget(note("Choose a camera on each preview. The names stay the same in Discord when you switch previews. Set the count to 0 to remove all MAX cameras."));
	auto *table = new QTableWidget(0, 3);
	table->setObjectName("maxCameraAssignments");
	table->setAccessibleName("Camera assignments");
	table->setHorizontalHeaderLabels({"Camera", "Preview", "Status"});
	table->verticalHeader()->hide();
	table->verticalHeader()->setDefaultSectionSize(29);
	table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	table->setSelectionBehavior(QAbstractItemView::SelectRows);
	table->setSelectionMode(QAbstractItemView::SingleSelection);
	table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
	table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	table->setFixedHeight(156);
	layout->addWidget(table);
	auto *keep = new QCheckBox("Keep cameras listed when OBS MAX closes");
	keep->setObjectName("maxKeepListed");
	keep->setChecked(keepListed);
	layout->addWidget(keep);
	layout->addWidget(note("All video stops on exit. " + listHelp()));
	auto *warning = note({});
	warning->setObjectName("maxCountWarning");
	warning->setStyleSheet("color: #ffca85;");
	layout->addWidget(warning);
	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::RestoreDefaults |
					    QDialogButtonBox::Cancel);
	buttons->button(QDialogButtonBox::RestoreDefaults)->setText("Restore Defaults");
	layout->addWidget(buttons);
	auto update = [&] {
		const int next = count->value();
		table->setRowCount(next);
		for (int n = 1; n <= next; ++n) {
			auto *p = assignedPanel(n);
			auto *camera = cameraAt(n);
			const QString status = !camera ? "New" : !camera->listed() ? "Unavailable" :
					       camera->running() ? "Live" : "Off";
			const QStringList values{VirtualCamera::name(n), p ? p->setup.caption : QString("Unassigned"), status};
			for (int i = 0; i < 3; ++i) {
				auto *item = new QTableWidgetItem(values[i]);
				item->setToolTip(values[i]);
				table->setItem(n - 1, i, item);
			}
		}
		keep->setEnabled(next > 0);
		QString text;
		bool blocked = false;
		if (next < cameraCount) {
			text = "Higher camera numbers will disappear. Their previews will stay open without a camera.";
			for (int n = next + 1; n <= cameraCount; ++n)
				if (cameraAt(n)->running()) {
					text = "Stop " + VirtualCamera::name(n) + " before removing it.";
					blocked = true;
					break;
				}
		}
		warning->setText(text);
		warning->setVisible(!text.isEmpty());
		buttons->button(QDialogButtonBox::Save)->setEnabled(!blocked);
	};
	connect(count, &QSpinBox::valueChanged, &dialog, update);
	connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dialog, [&] {
		count->setValue(VirtualCamera::DefaultCount);
		keep->setChecked(true);
	});
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
		const bool changed = cameraCount != count->value();
		const bool startupChanged = wasEnabled != startWithWindows->isChecked();
		QString error;
		if (startupChanged)
			error = Startup::validate(startWithWindows->isChecked(), command);
		if (!error.isEmpty()) {
			warning->setText(error);
			warning->show();
			return;
		}
		if (!setCameraCount(count->value(), error)) {
			warning->setText(error);
			warning->show();
			return;
		}
		keepListed = keep->isChecked();
		if (changed)
			showMessage(listHelp());
		persist();
		if (startupChanged && !Startup::save(startup, previousStartup, startWithWindows->isChecked(), command)) {
			warning->setText("Camera settings were saved. Windows startup could not be updated. Close and reopen OBS MAX Settings to check it.");
			warning->show();
			return;
		}
		dialog.accept();
	});
	update();
	count->setFocus();
	dialog.exec();
}

void Dock::repairCameras()
{
	if (!ownsCameras || unloading || cameraCount == 0) {
		showMessage("Set a camera count in OBS MAX Settings in the first writable MAX window.", true);
		return;
	}
	QStringList errors;
	for (int n = 1; n <= cameraCount; ++n) {
		QString error;
		if (!listCamera(n, error, true))
			errors << VirtualCamera::name(n) + " — " + error;
		if (auto *p = assignedPanel(n); p && p->available)
			p->showError(error);
	}
	showMessage(errors.isEmpty() ? "Camera list refreshed. " + listHelp() : errors.first(), !errors.isEmpty());
}
} // namespace OBSMax
