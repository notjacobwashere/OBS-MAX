#include "SourceTree.hpp"
#include "SourceTreeDelegate.hpp"

#include <widgets/OBSBasic.hpp>

#include <QMenu>
#include <QPainter>
#include <QSet>

#include "moc_SourceTree.cpp"

static inline OBSScene GetCurrentScene()
{
	OBSBasic *main = OBSBasic::Get();
	return main->GetCurrentScene();
}

SourceTree::SourceTree(QWidget *parent_) : QListView(parent_)
{
	SourceTreeModel *stm_ = new SourceTreeModel(this);
	setModel(stm_);
	setStyleSheet(QString("*[bgColor=\"1\"]{background-color:rgba(255,68,68,33%);}"
			      "*[bgColor=\"2\"]{background-color:rgba(255,255,68,33%);}"
			      "*[bgColor=\"3\"]{background-color:rgba(68,255,68,33%);}"
			      "*[bgColor=\"4\"]{background-color:rgba(68,255,255,33%);}"
			      "*[bgColor=\"5\"]{background-color:rgba(68,68,255,33%);}"
			      "*[bgColor=\"6\"]{background-color:rgba(255,68,255,33%);}"
			      "*[bgColor=\"7\"]{background-color:rgba(68,68,68,33%);}"
			      "*[bgColor=\"8\"]{background-color:rgba(255,255,255,33%);}"));

	UpdateNoSourcesMessage();
	connect(App(), &OBSApp::StyleChanged, this, &SourceTree::UpdateNoSourcesMessage);
	connect(App(), &OBSApp::StyleChanged, this, &SourceTree::UpdateIcons);

	setItemDelegate(new SourceTreeDelegate(this));
}

void SourceTree::UpdateIcons()
{
	SourceTreeModel *stm = GetStm();
	stm->SceneChanged();
}

void SourceTree::SetIconsVisible(bool visible)
{
	SourceTreeModel *stm = GetStm();

	iconsVisible = visible;
	stm->SceneChanged();
}

void SourceTree::ResetWidgets()
{
	OBSScene scene = GetCurrentScene();

	SourceTreeModel *stm = GetStm();
	stm->UpdateGroupState(false);

	for (int i = 0; i < stm->items.count(); i++) {
		QModelIndex index = stm->createIndex(i, 0, nullptr);
		setIndexWidget(index, new SourceTreeItem(this, stm->items[i]));
	}
}

void SourceTree::UpdateWidget(const QModelIndex &idx, obs_sceneitem_t *item)
{
	setIndexWidget(idx, new SourceTreeItem(this, item));
}

void SourceTree::UpdateWidgets(bool force)
{
	SourceTreeModel *stm = GetStm();

	for (int i = 0; i < stm->items.size(); i++) {
		obs_sceneitem_t *item = stm->items[i];
		SourceTreeItem *widget = GetItemWidget(i);

		if (!widget) {
			UpdateWidget(stm->createIndex(i, 0), item);
		} else {
			widget->Update(force);
		}
	}
}

void SourceTree::SelectItem(obs_sceneitem_t *sceneitem, bool select)
{
	SourceTreeModel *stm = GetStm();
	int i = 0;

	for (; i < stm->items.count(); i++) {
		if (stm->items[i] == sceneitem) {
			break;
		}
	}

	if (i == stm->items.count()) {
		return;
	}

	QModelIndex index = stm->createIndex(i, 0);
	if (index.isValid() && select != selectionModel()->isSelected(index)) {
		selectionModel()->select(index, select ? QItemSelectionModel::Select : QItemSelectionModel::Deselect);
	}
}

void SourceTree::mouseDoubleClickEvent(QMouseEvent *event)
{
	if (event->button() == Qt::LeftButton) {
		QListView::mouseDoubleClickEvent(event);
	}
}

namespace {
using Rows = QList<OBSSceneItem>;

bool collectSiblings(obs_scene_t *, obs_sceneitem_t *item, void *data)
{
	static_cast<Rows *>(data)->append(item);
	return true;
}

bool collectGroups(obs_scene_t *, obs_sceneitem_t *item, void *data)
{
	if (obs_sceneitem_is_group(item)) {
		static_cast<Rows *>(data)->append(item);
		obs_sceneitem_group_enum_items(item, collectGroups, data);
	}
	return true;
}

bool belowSelection(obs_scene_t *root, obs_sceneitem_t *item, const QSet<obs_sceneitem_t *> &selected)
{
	for (; item; item = obs_sceneitem_get_group(root, item))
		if (selected.contains(item))
			return true;
	return false;
}
} // namespace

void SourceTree::AddSubgroup()
{
	auto selected = selectedIndexes();
	if (selected.size() == 1) {
		OBSSceneItem parent = Get(selected.first().row());
		if (obs_sceneitem_is_group(parent))
			GetStm()->AddGroup(parent);
	}
}

void SourceTree::MoveOutOfGroup()
{
	auto root = GetCurrentScene();
	auto selected = selectedIndexes();
	if (selected.isEmpty())
		return;
	auto *group = obs_sceneitem_get_group(root, Get(selected.first().row()));
	if (!group)
		return;
	for (const auto &row : selected)
		if (obs_sceneitem_get_group(root, Get(row.row())) != group)
			return;
	MoveSelection(obs_sceneitem_get_group(root, group), group, true);
}

void SourceTree::AddMoveMenu(QMenu &menu)
{
	const auto root = GetCurrentScene();
	const auto rows = selectedIndexes();
	if (rows.isEmpty())
		return;
	QSet<obs_sceneitem_t *> selected;
	obs_sceneitem_t *parent = obs_sceneitem_get_group(root, Get(rows.first().row()));
	bool canMoveOut = parent != nullptr;
	for (const auto &index : rows) {
		auto item = Get(index.row());
		selected.insert(item);
		canMoveOut = canMoveOut && obs_sceneitem_get_group(root, item) == parent;
	}

	if (canMoveOut)
		menu.addAction("Move out of group", this, &SourceTree::MoveOutOfGroup);

	Rows groups;
	obs_scene_enum_items(root, collectGroups, &groups);
	if (groups.isEmpty())
		return;
	auto *choices = menu.addMenu("Move to group");
	if (GroupedItemsSelected()) {
		choices->addAction("Top level", this, [this] { MoveSelection(nullptr, nullptr, true); });
		choices->addSeparator();
	}
	for (const auto &group : groups) {
		if (belowSelection(root, group, selected))
			continue;
		QStringList parts;
		for (auto *current = group.Get(); current; current = obs_sceneitem_get_group(root, current))
			parts.prepend(QString::fromUtf8(obs_source_get_name(obs_sceneitem_get_source(current))));
		const auto path = parts.join("  /  ").replace("&", "&&");
		choices->addAction(path, this, [this, group] { MoveSelection(group, nullptr, true); });
	}
	choices->setEnabled(!choices->isEmpty());
}

bool SourceTree::MoveSelection(obs_sceneitem_t *group, obs_sceneitem_t *anchor, bool above)
{
	auto *main = OBSBasic::Get();
	auto root = GetCurrentScene();
	auto *target = group ? obs_sceneitem_group_get_scene(group) : root.Get();
	auto indices = selectedIndexes();
	if (!target || indices.isEmpty() || (anchor && obs_sceneitem_get_scene(anchor) != target))
		return false;

	std::sort(indices.begin(), indices.end());
	QSet<obs_sceneitem_t *> selected;
	Rows moving;
	for (const auto &index : indices) {
		const OBSSceneItem item = Get(index.row());
		/* Dragging a selected group moves its entire branch once. */
		if (!item || belowSelection(root, item, selected))
			continue;
		moving.append(item);
		selected.insert(item);
	}
	if (moving.isEmpty() || belowSelection(root, group, selected) || belowSelection(root, anchor, selected))
		return false;

	/* OBS renders from bottom to top. Choose the stable non-moving row
	 * immediately below the insertion point, including in collapsed groups. */
	Rows siblings;
	obs_scene_enum_items(target, collectSiblings, &siblings);
	OBSSceneItem previous;
	for (auto &row : siblings) {
		if (anchor == row.Get() && !above)
			break;
		if (!selected.contains(row.Get()) && (anchor || above))
			previous = row;
		if (anchor == row.Get())
			break;
	}
	OBSSceneItem destination = group;
	OBSData before = main->BackupScene(root);
	bool changed = false;
	auto update = [&] {
		for (auto &row : moving)
			if (obs_sceneitem_move_to_group(root, row, destination, previous))
				changed = true;
		if (changed && destination) {
			OBSDataAutoRelease data = obs_sceneitem_get_private_settings(destination);
			obs_data_set_bool(data, "collapsed", false);
		}
	};
	ignoreReorder = true;
	obs_scene_atomic_update(root, [](void *data, obs_scene_t *) { (*static_cast<decltype(update) *>(data))(); },
				&update);
	ignoreReorder = false;
	if (!changed)
		return false;
	RefreshItems();
	const int first = GetStm()->items.indexOf(moving.first());
	if (first >= 0)
		scrollTo(GetStm()->index(first, 0));
	auto after = main->BackupScene(root);
	const auto label = QTStr("Undo.ReorderSources").arg(obs_source_get_name(obs_scene_get_source(root)));
	main->CreateSceneUndoRedoAction(label, before, after);
	main->SaveProject();
	return true;
}

void SourceTree::dropEvent(QDropEvent *event)
{
	if (event->source() != this) {
		QListView::dropEvent(event);
		return;
	}
	auto scene = GetCurrentScene();
	const int row = indexAt(event->position().toPoint()).row();
	const auto where = dropIndicatorPosition();
	OBSSceneItem item = row >= 0 ? Get(row) : OBSSceneItem();
	bool moved = false;
	if (!item || where == QAbstractItemView::OnViewport)
		moved = MoveSelection(nullptr, nullptr, false);
	else if (obs_sceneitem_is_group(item) && where != QAbstractItemView::AboveItem)
		moved = MoveSelection(item, nullptr, true);
	else
		moved = MoveSelection(obs_sceneitem_get_group(scene, item), item, where == QAbstractItemView::AboveItem);
	if (!moved) {
		event->ignore();
		return;
	}
	/* The OBS backend has already completed the move. Do not let Qt
	 * remove the original rows again after the internal drop. */
	event->setDropAction(Qt::CopyAction);
	event->accept();
}

void SourceTree::selectionChanged(const QItemSelection &selected, const QItemSelection &deselected)
{
	// Avoids a crash during startup due to a circular call to OBSBasic which is still in its constructor.
	// This is a symptom of the entire event hierarchy with the SourceTree being messy.
	if (selected.size() == 0 && deselected.size() == 0) {
		return;
	}

	{
		QSignalBlocker sourcesSignalBlocker(this);
		SourceTreeModel *stm = GetStm();

		QModelIndexList selectedIdxs = selected.indexes();
		QModelIndexList deselectedIdxs = deselected.indexes();

		for (int i = 0; i < selectedIdxs.count(); i++) {
			int idx = selectedIdxs[i].row();
			obs_sceneitem_select(stm->items[idx], true);
		}

		for (int i = 0; i < deselectedIdxs.count(); i++) {
			int idx = deselectedIdxs[i].row();
			obs_sceneitem_select(stm->items[idx], false);
		}

		OBSBasic::Get()->UpdateContextBarDeferred();
		OBSBasic::Get()->UpdateEditMenu();
	}

	QListView::selectionChanged(selected, deselected);
}

void SourceTree::NewGroupEdit(int row)
{
	if (!Edit(row)) {
		OBSBasic *main = OBSBasic::Get();
		main->undo_s.pop_disabled();

		blog(LOG_WARNING, "Uh, somehow the edit didn't process, this "
				  "code should never be reached.\nAnd by "
				  "\"never be reached\", I mean that "
				  "theoretically, it should be\nimpossible "
				  "for this code to be reached. But if this "
				  "code is reached,\nfeel free to laugh at "
				  "Lain, because apparently it is, in fact, "
				  "actually\npossible for this code to be "
				  "reached. But I mean, again, theoretically\n"
				  "it should be impossible. So if you see "
				  "this in your log, just know that\nit's "
				  "really dumb, and depressing. But at least "
				  "the undo/redo action is\nstill covered, so "
				  "in theory things *should* be fine. But "
				  "it's entirely\npossible that they might "
				  "not be exactly. But again, yea. This "
				  "really\nshould not be possible.");

		OBSData redoSceneData = main->BackupScene(GetCurrentScene());

		QString text = QTStr("Undo.GroupItems").arg("Unknown");
		main->CreateSceneUndoRedoAction(text, undoSceneData, redoSceneData);

		undoSceneData = nullptr;
	}
}

bool SourceTree::Edit(int row)
{
	SourceTreeModel *stm = GetStm();
	if (row < 0 || row >= stm->items.count()) {
		return false;
	}

	QModelIndex index = stm->createIndex(row, 0);
	QWidget *widget = indexWidget(index);
	SourceTreeItem *itemWidget = reinterpret_cast<SourceTreeItem *>(widget);
	if (!itemWidget)
		return false;
	if (itemWidget->IsEditing()) {
#ifdef __APPLE__
		itemWidget->ExitEditMode(true);
#endif
		return false;
	}

	itemWidget->EnterEditMode();
	edit(index);
	return true;
}

bool SourceTree::MultipleBaseSelected() const
{
	const auto selected = selectedIndexes();
	if (selected.isEmpty())
		return false;
	const auto &items = GetStm()->items;
	const auto *parent = obs_sceneitem_get_scene(items[selected.first().row()]);
	return parent && std::all_of(selected.cbegin(), selected.cend(), [&](const QModelIndex &index) {
		return obs_sceneitem_get_scene(items[index.row()]) == parent;
	});
}

bool SourceTree::GroupsSelected() const
{
	SourceTreeModel *stm = GetStm();
	QModelIndexList selectedIndices = selectedIndexes();

	OBSScene scene = GetCurrentScene();

	if (selectedIndices.size() < 1) {
		return false;
	}

	for (auto &idx : selectedIndices) {
		obs_sceneitem_t *item = stm->items[idx.row()];
		if (!obs_sceneitem_is_group(item)) {
			return false;
		}
	}

	return true;
}

bool SourceTree::GroupedItemsSelected() const
{
	SourceTreeModel *stm = GetStm();
	QModelIndexList selectedIndices = selectedIndexes();
	OBSScene scene = GetCurrentScene();

	if (!selectedIndices.size()) {
		return false;
	}

	for (auto &idx : selectedIndices) {
		obs_sceneitem_t *item = stm->items[idx.row()];
		obs_scene *itemScene = obs_sceneitem_get_scene(item);

		if (itemScene != scene) {
			return true;
		}
	}

	return false;
}

void SourceTree::Remove(OBSSceneItem item, OBSScene scene)
{
	OBSBasic *main = OBSBasic::Get();
	GetStm()->Remove(item);
	main->SaveProject();

	if (!main->SavingDisabled()) {
		obs_source_t *sceneSource = obs_scene_get_source(scene);
		obs_source_t *itemSource = obs_sceneitem_get_source(item);
		blog(LOG_INFO, "User Removed source '%s' (%s) from scene '%s'", obs_source_get_name(itemSource),
		     obs_source_get_id(itemSource), obs_source_get_name(sceneSource));
	}
}

void SourceTree::GroupSelectedItems()
{
	QModelIndexList indices = selectedIndexes();
	std::sort(indices.begin(), indices.end());
	GetStm()->GroupSelectedItems(indices);
}

void SourceTree::UngroupSelectedGroups()
{
	QModelIndexList indices = selectedIndexes();
	GetStm()->UngroupSelectedGroups(indices);
}

void SourceTree::AddGroup()
{
	GetStm()->AddGroup();
}

void SourceTree::UpdateNoSourcesMessage()
{
	QString file = !App()->IsThemeDark() ? ":res/images/no_sources.svg" : "theme:Dark/no_sources.svg";
	iconNoSources.load(file);

	QTextOption opt(Qt::AlignHCenter);
	opt.setWrapMode(QTextOption::WordWrap);
	textNoSources.setTextOption(opt);
	textNoSources.setText(QTStr("NoSources.Label").replace("\n", "<br/>"));

	textPrepared = false;
}

void SourceTree::paintEvent(QPaintEvent *event)
{
	SourceTreeModel *stm = GetStm();
	if (stm && !stm->items.count()) {
		QPainter p(viewport());

		if (!textPrepared) {
			textNoSources.prepare(QTransform(), p.font());
			textPrepared = true;
		}

		QRectF iconRect = iconNoSources.viewBoxF();
		iconRect.setSize(QSizeF(32.0, 32.0));

		QSizeF iconSize = iconRect.size();
		QSizeF textSize = textNoSources.size();
		QSizeF thisSize = size();
		const qreal spacing = 16.0;

		qreal totalHeight = iconSize.height() + spacing + textSize.height();

		qreal x = thisSize.width() / 2.0 - iconSize.width() / 2.0;
		qreal y = thisSize.height() / 2.0 - totalHeight / 2.0;
		iconRect.moveTo(std::round(x), std::round(y));
		iconNoSources.render(&p, iconRect);

		x = thisSize.width() / 2.0 - textSize.width() / 2.0;
		y += spacing + iconSize.height();
		p.drawStaticText(x, y, textNoSources);
	} else {
		QListView::paintEvent(event);
	}
}
