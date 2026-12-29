/*
 * GopherView.h - window of the Gopher instrument
 *
 * Copyright (c) 2026 Roland Guerriere
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#ifndef LMMS_GUI_GOPHER_VIEW_H
#define LMMS_GUI_GOPHER_VIEW_H

#include <QPointer>

#include "AutomatableModel.h"
#include "Gopher.h"
#include "InstrumentView.h"

class QDropEvent;
class QLabel;
class QListWidgetItem;
class QPushButton;

namespace lmms
{

class PlayHandle;

namespace gui
{

class GopherList;
class GopherStage;
class Knob;
class ModernSegmented;
class ModernToggle;

class GopherView : public InstrumentView
{
	Q_OBJECT
public:
	GopherView(Gopher* gopher, QWidget* parent);
	~GopherView() override;

	QSize sizeHint() const override { return minimumSize(); }
	QSize minimumSizeHint() const override { return minimumSize(); }
	bool isResizable() const override { return true; }
	bool hasOwnKeyboard() const override { return true; }

	//! Whether the dragged data holds samples or a folder
	bool canDrop(const QDropEvent* event) const;
	//! Put dropped samples on @p key and the free keys after it. Without a key (-1) they only go to the list.
	bool drop(QDropEvent* event, int key);

	void showKeyMenu(int key, const QPoint& globalPos);

	//! Move a pad to the next key that is played on a MIDI keyboard, the computer keyboard or the stage
	void waitForKey(GopherPad* pad);
	bool isWaitingForKey() const { return static_cast<bool>(m_keyConnection); }
	void stopWaitingForKey();

	//! Show the sampler of a pad in place of the cards, or the cards again (null)
	void editPad(GopherPad* pad);
	bool isEditing() const { return m_editor != nullptr; }

protected:
	void paintEvent(QPaintEvent* event) override;
	void resizeEvent(QResizeEvent* event) override;
	void hideEvent(QHideEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;
	void dragEnterEvent(QDragEnterEvent* event) override;
	void dropEvent(QDropEvent* event) override;

private:
	enum class ListTab { Kit, Folder };

	void modelChanged() override;

	void openSamples(int key);
	void openFolder();
	//! Assign in one undo step, starting at @p key and continuing on free keys
	void assignFiles(const QStringList& files, int key);
	void assignSample(const GopherSamplePtr& sample, int key);
	//! Put a sample of the list on the next key that is played
	void waitForKey(QListWidgetItem* item);
	void startWaitingForKey(const QString& name);
	void keyPlayed(int key);
	void showStatus(const QString& text);

	void kitChanged();
	void refreshList();
	void fillKitList();
	void fillFolderList();
	void activateItem(QListWidgetItem* item);
	void showListMenu(const QPoint& pos);
	void padSelected(GopherPad* pad);
	void layoutEditor();
	void updateEditButton();
	void preview(QListWidgetItem* item);
	void stopPreview();

	Gopher* m_gopher;
	GopherStage* m_stage;
	GopherList* m_list;

	IntModel m_tabModel;
	ModernSegmented* m_tabs;
	ModernToggle* m_oneShotToggle;
	QPushButton* m_editButton;
	QPushButton* m_openButton;
	QPushButton* m_folderButton;
	Knob* m_volumeKnob;
	Knob* m_panningKnob;
	Knob* m_tuneKnob;

	//! Covers the cards while a sample is edited
	QWidget* m_editorPanel;
	QPointer<PluginView> m_editor;
	GopherPad* m_editedPad = nullptr;

	//! What goes on the next key that is played: one of these, while m_keyConnection is connected
	GopherPad* m_waitingPad = nullptr;
	GopherSamplePtr m_waitingSample;
	QString m_waitingFile;
	QString m_waitingName;
	QMetaObject::Connection m_keyConnection;

	QString m_status;
	QString m_shownFolder;
	PlayHandle* m_preview = nullptr;

	friend class GopherList;
};

} // namespace gui

} // namespace lmms

#endif // LMMS_GUI_GOPHER_VIEW_H
