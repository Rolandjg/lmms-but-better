/*
 * MidiClipView.cpp - implementation of class MidiClipView which displays notes
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2005-2007 Danny McRae <khjklujn/at/yahoo.com>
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

#include "MidiClipView.h"


#include <algorithm>
#include <cmath>
#include <QApplication>
#include <QInputDialog>
#include <QMenu>
#include <QMessageBox>

#include "BounceToAudio.h"
#include "TrackQuickActions.h"
#include <QPainter>
#include <QPaintEvent>
#include <set>

#include "AutomationEditor.h"
#include "ConfigManager.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "GuiApplication.h"
#include "InlineAutomationOverlay.h"
#include "InstrumentTrackView.h"
#include "lmmsconfig.h"
#include "MidiClip.h"
#include "PianoRoll.h"
#include "ProjectJournal.h"
#include "RenameDialog.h"
#include "SongEditor.h"
#include "TrackContainerView.h"
#include "TrackView.h"

namespace lmms::gui
{

constexpr int BeatStepButtonOffset = 4;
//! Steps are visually grouped by beats
constexpr int StepsPerBeat = 4;

MidiClipView::MidiClipView( MidiClip* clip, TrackView* parent ) :
	ClipView( clip, parent ),
	m_clip( clip ),
	m_paintPixmap(),
	m_noteFillColor(255, 255, 255, 220),
	m_noteBorderColor(255, 255, 255, 220),
	m_mutedNoteFillColor(100, 100, 100, 220),
	m_mutedNoteBorderColor(100, 100, 100, 220),
	m_stepOnColor(160, 255, 248),
	m_stepOffColor(11, 13, 14),
	m_stepOffLightColor(36, 39, 43),
	m_stepHighlightColor(167, 227, 223, 200),
	// TODO if this option is ever added to the GUI, rename it to legacysepattern
	m_legacySEPattern(ConfigManager::inst()->value("ui", "legacysebb", "0").toInt())
{
	connect( getGUI(), &GuiApplication::currentMidiClipChanged,
			this, qOverload<>(&MidiClipView::update));
	update();

	setStyle( QApplication::style() );
}




MidiClip* MidiClipView::getMidiClip()
{
	return m_clip;
}




//! The area covered by the step cells of a beat clip
QRect MidiClipView::beatStepRowRect() const
{
	return QRect(BORDER_WIDTH, BeatStepButtonOffset,
		width() - 2 * BORDER_WIDTH, height() - 2 * BeatStepButtonOffset);
}




//! Step index at the given widget position, or -1 if outside the step row
int MidiClipView::beatStepAt(const QPoint& pos) const
{
	const QRect row = beatStepRowRect();
	if (!row.contains(pos) || row.width() <= 0) { return -1; }

	const int steps = std::max(1, m_clip->steps());
	return std::min((pos.x() - row.x()) * steps / row.width(), steps - 1);
}




void MidiClipView::update()
{
	if (!m_clip) { return; }
	const QString name = m_clip->name();
	const QString instance = m_clip->isInstance() ? tr("Instance of %1").arg(m_clip->instanceLabel()) : QString();
	setToolTip(name.isEmpty() || instance.isEmpty() ? name + instance : name + "\n" + instance);

	ClipView::update();
}




void MidiClipView::onClipDestroyed()
{
	m_clip = nullptr;
	ClipView::onClipDestroyed();
}




void MidiClipView::openInPianoRoll()
{
	auto pRoll = getGUI()->pianoRoll();
	pRoll->setCurrentMidiClip(m_clip);
	pRoll->parentWidget()->show();
	pRoll->show();
	pRoll->setFocus();
}





void MidiClipView::setGhostInPianoRoll()
{
	auto pRoll = getGUI()->pianoRoll();
	pRoll->setGhostMidiClip(m_clip);
	pRoll->parentWidget()->show();
	pRoll->show();
	pRoll->setFocus();
}

void MidiClipView::setGhostInAutomationEditor()
{
	auto aEditor = getGUI()->automationEditor();
	aEditor->setGhostMidiClip(m_clip);
	aEditor->parentWidget()->show();
	aEditor->show();
	aEditor->setFocus();
}

void MidiClipView::resetName() { m_clip->setName(""); }




void MidiClipView::changeName()
{
	QString s = m_clip->name();
	RenameDialog rename_dlg( s );
	rename_dlg.exec();
	m_clip->setName( s );
}




void MidiClipView::transposeSelection()
{
	const auto selection = getClickedClips();

	// Calculate the key boundaries for all clips
	int highest = 0;
	int lowest = NumKeys - 1;
	for (ClipView* clipview: selection)
	{
		if (auto mcv = qobject_cast<MidiClipView*>(clipview))
		{
			if (auto bounds = boundsForNotes(mcv->getMidiClip()->notes()))
			{
				lowest = std::min(bounds->lowest, lowest);
				highest = std::max(bounds->highest, highest);
			}
		}
	}

	int semitones = QInputDialog::getInt(this, tr("Transpose"), tr("Semitones to transpose by:"),
		/*start*/ 0, /*min*/ -lowest, /*max*/ (NumKeys - 1 - highest));

	if (semitones == 0) { return; }

	// TODO make this not crash
	// Engine::getSong()->addJournalCheckPoint();

	JournalGroup journalGroup(Engine::projectJournal());
	std::vector<MidiClip*> changedClips;
	QSet<Track*> m_changedTracks;
	for (ClipView* clipview: selection)
	{
		auto mcv = qobject_cast<MidiClipView*>(clipview);
		if (!mcv) { continue; }

		auto clip = mcv->getMidiClip();
		if (clip->notes().empty()) { continue; }

		auto track = clipview->getTrackView()->getTrack();
		if (!m_changedTracks.contains(track))
		{
			track->addJournalCheckPoint();
			m_changedTracks.insert(track);
		}

		// The notes of a family must only be transposed once
		if (std::any_of(changedClips.begin(), changedClips.end(),
			[clip](const MidiClip* other) { return other->sharesNotesWith(clip); })) { continue; }
		changedClips.push_back(clip);

		for (Note* note: clip->notes())
		{
			note->setKey(note->key() + semitones);
		}
		emit clip->dataChanged();
	}
	// At least one clip must have notes to show the transpose dialog, so something *has* changed
	Engine::getSong()->setModified();
}




QVector<MidiClip*> MidiClipView::clickedMidiClips()
{
	QVector<MidiClip*> clips;
	for (ClipView* view : getClickedClips())
	{
		auto midiView = qobject_cast<MidiClipView*>(view);
		if (midiView && midiView->getMidiClip()) { clips.append(midiView->getMidiClip()); }
	}
	return clips;
}




void MidiClipView::changeInstanceLabel()
{
	QString label = m_clip->instanceLabel();
	RenameDialog dialog(label);
	dialog.exec();
	if (!m_clip || !m_clip->isInstance() || label.trimmed() == m_clip->instanceLabel()) { return; }

	const auto families = MidiClip::instanceFamilies();
	const bool used = std::any_of(families.begin(), families.end(),
		[&label](const auto& family) { return family.label == label.trimmed(); });
	if (used || label.trimmed().isEmpty())
	{
		QMessageBox::information(this, tr("Change instance label"), used
			? tr("There already are instances labelled \"%1\".").arg(label.trimmed())
			: tr("The label of instances can not be empty."));
		return;
	}
	m_clip->addJournalCheckPoint();
	m_clip->setInstanceLabel(label);
	Engine::getSong()->setModified();
}




void MidiClipView::makeSelectionUnique()
{
	JournalGroup journalGroup(Engine::projectJournal());
	for (MidiClip* clip : clickedMidiClips())
	{
		if (!clip->isInstance()) { continue; }
		clip->addJournalCheckPoint();
		clip->makeUnique();
	}
	Engine::getSong()->setModified();
}




void MidiClipView::addSelectionToNewFamily()
{
	const auto clips = clickedMidiClips();
	JournalGroup journalGroup(Engine::projectJournal());
	for (MidiClip* clip : clips) { clip->addJournalCheckPoint(); }
	MidiClip::startNewFamily({clips.begin(), clips.end()});
	Engine::getSong()->setModified();
}




void MidiClipView::addSelectionToInstances(const QString& id)
{
	JournalGroup journalGroup(Engine::projectJournal());
	for (MidiClip* clip : clickedMidiClips())
	{
		if (clip->instanceId() == id) { continue; }
		clip->addJournalCheckPoint();
		clip->joinInstances(id);
	}
	Engine::getSong()->setModified();
}




void MidiClipView::addInstanceActions(QMenu* menu)
{
	const auto clips = clickedMidiClips();
	const bool anyInstance = std::any_of(clips.begin(), clips.end(), [](const MidiClip* c) { return c->isInstance(); });

	menu->addSeparator();
	if (m_clip->isInstance())
	{
		menu->addAction(embed::getIcon("edit_rename"), tr("Change instance label"),
			this, &MidiClipView::changeInstanceLabel);
	}
	if (anyInstance)
	{
		menu->addAction(embed::getIcon("edit_unlink"), clips.size() > 1 ? tr("Make selection unique") : tr("Make unique"),
			this, &MidiClipView::makeSelectionUnique);
	}

	auto familyMenu = new QMenu(tr("Add to instances"), menu);
	familyMenu->setIcon(embed::getIcon("edit_merge"));
	familyMenu->addAction(tr("New family"), this, &MidiClipView::addSelectionToNewFamily);
	familyMenu->addSeparator();
	for (const auto& family : MidiClip::instanceFamilies())
	{
		// An ampersand would mark a shortcut key
		const auto menuText = [](QString text) { return text.replace("&", "&&"); };
		// Each of the clips the family was made from has its own notes, so let the user choose
		const bool choosePart = family.parts.size() > 1;
		QMenu* partMenu = choosePart ? familyMenu->addMenu(menuText(family.label)) : familyMenu;
		for (const auto& part : family.parts)
		{
			// Nothing to do if all clicked clips are linked to these already
			if (std::all_of(clips.begin(), clips.end(),
				[&part](const MidiClip* c) { return c->instanceId() == part.id; })) { continue; }

			QString name = family.label;
			if (choosePart)
			{
				name = part.firstClip->name();
				if (name.isEmpty())
				{
					name = tr("%1, bar %2").arg(part.firstClip->getTrack()->name())
						.arg(part.firstClip->startPosition().getBar() + 1);
				}
			}
			partMenu->addAction(tr("%1 (%n clip(s))", "", part.clipCount).arg(menuText(name)),
				[this, id = part.id] { addSelectionToInstances(id); });
		}
	}
	menu->addMenu(familyMenu);
}




void MidiClipView::constructContextMenu( QMenu * _cm )
{
	bool isBeat = m_clip->type() == MidiClip::Type::BeatClip;
	if (m_clip->getTrack()->trackContainer() == Engine::getSong())
	{
		_cm->addAction(tr("Bounce to audio"), this,
			[this] { bounceToAudio(getTrackView(), m_clip); });
	}


	auto a = new QAction(embed::getIcon("piano"), tr("Open in piano-roll"), _cm);
	_cm->insertAction( _cm->actions()[0], a );
	connect( a, SIGNAL(triggered(bool)),
					this, SLOT(openInPianoRoll()));

	auto b = new QAction(embed::getIcon("ghost_note"), tr("Set as ghost in piano-roll"), _cm);
	if( m_clip->empty() ) { b->setEnabled( false ); }
	_cm->insertAction( _cm->actions()[1], b );
	connect( b, SIGNAL(triggered(bool)),
					this, SLOT(setGhostInPianoRoll()));

	auto c = new QAction(embed::getIcon("automation_ghost_note"), tr("Set as ghost in automation editor"), _cm);
	if (m_clip->empty()) { c->setEnabled(false); }
	_cm->insertAction(_cm->actions()[2], c);
	connect(c, &QAction::triggered, this, &MidiClipView::setGhostInAutomationEditor);

	const bool abletonInline = SongEditor::abletonStyleAutomationEnabled()
		&& !fixedClips()
		&& getTrackView() && getTrackView()->getTrack()
		&& getTrackView()->getTrack()->supportsInlineAutomation();
	auto addAuto = new QAction(embed::getIcon("add_automation"),
		abletonInline ? tr("Add automation…") : tr("Add automation track…"), _cm);
	_cm->insertAction(_cm->actions()[3], addAuto);
	connect(addAuto, &QAction::triggered, this, [this, abletonInline] {
		if (abletonInline)
		{
			if (!getTrackView()) { return; }
			QPointer<Track> track(getTrackView()->getTrack());
			if (!track) { return; }
			TrackAutomationDialog dialog(track, getTrackView()->window());
			dialog.setWindowTitle(tr("Automation — %1").arg(track->name()));
			if (dialog.exec() == QDialog::Accepted && dialog.selectedModel() && track)
			{
				showInlineAutomationForModel(dialog.selectedModel(), track);
			}
		}
		else
		{
			quickAddAutomationTrack(getTrackView(), m_clip);
		}
	});

	_cm->insertSeparator(_cm->actions()[4]);
	_cm->addSeparator();

	_cm->addAction( embed::getIcon( "edit_erase" ),
			tr( "Clear all notes" ), m_clip, SLOT(clear()));

	if (canMergeSelection(getClickedClips()))
	{
		_cm->addAction(
			embed::getIcon("edit_merge"),
			tr("Merge Selection"),
			[this]() { mergeClips(getClickedClips()); }
		);
	}

	_cm->addAction(embed::getIcon("clear_notes_out_of_bounds"), tr("Clear notes out of bounds"), [this]() { bulkClearNotesOutOfBounds(getClickedClips()); });

	if (!isBeat)
	{
		_cm->addAction(embed::getIcon("scale"), tr("Transpose"), this, &MidiClipView::transposeSelection);
	}
	addInstanceActions(_cm);
	_cm->addSeparator();

	_cm->addAction( embed::getIcon( "reload" ), tr( "Reset name" ),
						this, SLOT(resetName()));
	_cm->addAction( embed::getIcon( "edit_rename" ),
						tr( "Change name" ),
						this, SLOT(changeName()));

	if (isBeat)
	{
		_cm->addSeparator();

		_cm->addAction( embed::getIcon( "step_btn_add" ),
			tr( "Add steps" ), m_clip, SLOT(addSteps()));
		_cm->addAction( embed::getIcon( "step_btn_remove" ),
			tr( "Remove steps" ), m_clip, SLOT(removeSteps()));
		_cm->addAction( embed::getIcon( "step_btn_duplicate" ),
			tr( "Clone Steps" ), m_clip, SLOT(cloneSteps()));
	}
}



bool MidiClipView::canMergeSelection(QVector<ClipView*> clipvs)
{
	// Can't merge a single Clip
	if (clipvs.size() < 2) { return false; }

	// We check if the owner of the first Clip is an Instrument Track
	bool isInstrumentTrack = dynamic_cast<InstrumentTrackView*>(clipvs.at(0)->getTrackView());

	// Then we create a set with all the Clips owners
	std::set<TrackView*> ownerTracks;
	for (auto clipv: clipvs) { ownerTracks.insert(clipv->getTrackView()); }

	// Can merge if there's only one owner track and it's an Instrument Track
	return isInstrumentTrack && ownerTracks.size() == 1;
}

void MidiClipView::mergeClips(QVector<ClipView*> clipvs)
{
	// Get the track that we are merging Clips in
	auto track = dynamic_cast<InstrumentTrack*>(clipvs.at(0)->getTrackView()->getTrack());

	if (!track)
	{
		qWarning("Warning: Couldn't retrieve InstrumentTrack in mergeClips()");
		return;
	}

	// For Undo/Redo
	track->addJournalCheckPoint();
	JournallingGuard trackGuard(track, false);

	// Find the earliest position of all the selected ClipVs
	const auto earliestClipV = std::min_element(clipvs.constBegin(), clipvs.constEnd(),
		[](ClipView* a, ClipView* b)
		{
			return a->getClip()->startPosition() <
				b->getClip()->startPosition();
		}
	);
	const TimePos earliestPos = (*earliestClipV)->getClip()->startPosition();

	// Find the latest position of all the selected ClipVs
	const auto latestClipV = std::max_element(clipvs.constBegin(), clipvs.constEnd(),
	[](ClipView* a, ClipView* b)
	{
		return a->getClip()->endPosition() <
			b->getClip()->endPosition();
	}
	);
	const TimePos latestPos = (*latestClipV)->getClip()->endPosition();


	// Create a clip where all notes will be added
	auto newMidiClip = dynamic_cast<MidiClip*>(track->createClip(earliestPos));
	if (!newMidiClip)
	{
		qWarning("Warning: Failed to convert Clip to MidiClip on mergeClips");
		return;
	}

	JournallingGuard newClipGuard(newMidiClip, false);

	// Add the notes and remove the Clips that are being merged
	for (auto clipv: clipvs)
	{
		// Convert ClipV to MidiClipView
		auto mcView = dynamic_cast<MidiClipView*>(clipv);

		if (!mcView)
		{
			qWarning("Warning: Non-MidiClip Clip on InstrumentTrack");
			continue;
		}

		const NoteVector& currentClipNotes = mcView->getMidiClip()->notes();
		TimePos mcViewPos = mcView->getMidiClip()->startPosition() + mcView->getMidiClip()->startTimeOffset();

		const TimePos clipStartTime = -mcView->getMidiClip()->startTimeOffset();
		const TimePos clipEndTime = mcView->getMidiClip()->length() - mcView->getMidiClip()->startTimeOffset();

		for (Note* note: currentClipNotes)
		{
			const TimePos newNoteStart = std::max(note->pos(), clipStartTime);
			const TimePos newNoteEnd = std::min(note->endPos(), clipEndTime);
			const TimePos newLength = newNoteEnd - newNoteStart;
			if (newLength > 0)
			{
				Note* newNote = newMidiClip->addNote(*note, false);
				newNote->setPos(newNoteStart + (mcViewPos - earliestPos));
				newNote->setLength(newLength);
			}
		}

		// We disable the journalling system before removing, so the
		// removal doesn't get added to the undo/redo history
		clipv->getClip()->saveJournallingState(false);
		// No need to check for nullptr because we check while building the clipvs QVector
		clipv->remove();
	}

	// Update length to extend from the start of the first clip to the end of the last clip
	newMidiClip->changeLength(latestPos - earliestPos);
	newMidiClip->setAutoResize(false);
	// Rearrange notes because we might have moved them
	newMidiClip->rearrangeAllNotes();
	// Update song
	Engine::getSong()->setModified();
	getGUI()->songEditor()->update();
}

void MidiClipView::clearNotesOutOfBounds()
{
	Track* track = m_clip->getTrack();
	track->addJournalCheckPoint();
	JournallingGuard trackGuard(track, false);

	auto newClip = m_clip->clone();
	newClip->clearNotes();

	TimePos startBound = -m_clip->startTimeOffset();
	TimePos endBound = m_clip->length() - m_clip->startTimeOffset();

	for (Note const* note: m_clip->notes())
	{
		const TimePos newNoteStart = std::max(note->pos(), startBound) - startBound;
		const TimePos newNoteEnd = std::min(note->endPos(), endBound) - startBound;
		const TimePos newLength = newNoteEnd - newNoteStart;
		if (newLength > 0)
		{
			Note newNote = Note{*note};
			newNote.setPos(newNoteStart);
			newNote.setLength(newLength);
			newClip->addNote(newNote, false);
		}
	}
	newClip->setStartTimeOffset(0);
	newClip->changeLength(m_clip->length());
	newClip->updateLength();

	remove();
}

void MidiClipView::bulkClearNotesOutOfBounds(QVector<ClipView*> clipvs)
{
	for (auto clipv: clipvs)
	{
		// Convert ClipV to MidiClipView
		auto mcView = dynamic_cast<MidiClipView*>(clipv);
		if (!mcView)
		{
			qWarning("Warning: Non-MidiClip Clip on InstrumentTrack");
			continue;
		}
		mcView->clearNotesOutOfBounds();
	}
	Engine::getSong()->setModified();
	getGUI()->songEditor()->update();
}


void MidiClipView::dragStepsTo(int step, Qt::KeyboardModifiers modifiers)
{
	if (step == m_stepDrag.last) { return; }

	// Shift: every other step, Ctrl+Shift: one step per beat
	int interval = 1;
	if (modifiers & Qt::ShiftModifier)
	{
		// The physical Ctrl key is Meta on macOS
		interval = modifiers & (Qt::ControlModifier | Qt::MetaModifier) ? StepsPerBeat : 2;
	}

	// Fast movements can skip steps, so visit all of them
	const int direction = step > m_stepDrag.last ? 1 : -1;
	bool changed = false;
	while (m_stepDrag.last != step)
	{
		// Going back towards the start undoes the steps left behind
		if ((m_stepDrag.last - m_stepDrag.anchor) * direction < 0)
		{
			if (const auto it = m_stepDrag.covered.find(m_stepDrag.last); it != m_stepDrag.covered.end())
			{
				m_clip->setStep(it->first, false);
				for (const Note& note : it->second) { m_clip->addNote(note, false); }
				m_stepDrag.covered.erase(it);
				changed = true;
			}
			m_stepDrag.last += direction;
			continue;
		}

		m_stepDrag.last += direction;
		const int current = m_stepDrag.last;
		if ((current - m_stepDrag.anchor) % interval != 0) { continue; }

		auto& before = m_stepDrag.covered[current];
		for (const Note* note : m_clip->notes())
		{
			if (note->type() == Note::Type::Step && note->pos() == TimePos::stepPosition(current))
			{
				before.push_back(*note);
			}
		}

		if ((m_clip->noteAtStep(current) != nullptr) == m_stepDrag.enable) { continue; }
		if (m_stepDrag.enable) { m_clip->addStepNote(current)->setVolume(m_stepDrag.volume); }
		else { m_clip->setStep(current, false); }
		changed = true;
	}
	if (!changed) { return; }

	// The volume was set after the notes were announced
	if (m_stepDrag.volume != DefaultVolume) { emit m_clip->dataChanged(); }
	stepsEdited();
}




void MidiClipView::changeDraggedVolume(int delta)
{
	if (delta == 0 || !m_stepDrag.enable) { return; }

	// Same range as when scrolling over a single step
	const auto changed = [delta](int volume) { return std::clamp(volume + delta, 0, 100); };
	m_stepDrag.volume = changed(m_stepDrag.volume);
	for (const auto& [step, before] : m_stepDrag.covered)
	{
		if (Note* note = m_clip->noteAtStep(step)) { note->setVolume(changed(note->getVolume())); }
	}
	emit m_clip->dataChanged();
	m_clip->updatePatternTrack();
	stepsEdited();
}




void MidiClipView::endStepDrag()
{
	m_stepDrag = {};
	qApp->removeEventFilter(this);
}




void MidiClipView::stepsEdited()
{
	Engine::getSong()->setModified();
	update();
	if (auto pr = getGUI()->pianoRollIfCreated(); pr && pr->currentMidiClip() == m_clip) { pr->update(); }
}




//! Only installed during step drags, so that scrolling affects the dragged steps wherever the cursor is
bool MidiClipView::eventFilter(QObject* watched, QEvent* event)
{
	if (event->type() != QEvent::Wheel || m_stepDrag.button == Qt::NoButton)
	{
		return ClipView::eventFilter(watched, event);
	}

	auto we = static_cast<QWheelEvent*>(event);
	if (!m_clip || !(we->buttons() & m_stepDrag.button))
	{
		// The release got lost
		endStepDrag();
		return false;
	}

	// macOS scrolls horizontally while Shift is held
	const QPoint angle = we->angleDelta();
	const int steps = m_wheelSteps.steps(we, angle.y() != 0 ? angle.y() : angle.x());
	changeDraggedVolume(5 * steps * (we->inverted() ? -1 : 1));
	we->accept();
	return true;
}




void MidiClipView::contextMenuEvent(QContextMenuEvent* cme)
{
	if (m_stepDrag.button != Qt::NoButton)
	{
		cme->accept();
		return;
	}
	ClipView::contextMenuEvent(cme);
}




void MidiClipView::mousePressEvent( QMouseEvent * _me )
{
	if (!m_clip) { return; }
	if (m_stepDrag.button != Qt::NoButton)
	{
		// Ignore other buttons during a drag, unless its release got lost
		if (_me->button() != m_stepDrag.button && (_me->buttons() & m_stepDrag.button)) { return; }
		endStepDrag();
	}

	const auto pos = position(_me);

	bool displayPattern = fixedClips() || (pixelsPerBar() >= 96 && m_legacySEPattern);
	const int step = m_clip->type() == MidiClip::Type::BeatClip && displayPattern
		? beatStepAt(pos)
		: -1;

	bool editSteps = _me->button() == Qt::LeftButton;
#ifdef LMMS_BUILD_APPLE
	// Qt turns Ctrl+click into a right click on macOS
	constexpr auto ctrlShift = Qt::MetaModifier | Qt::ShiftModifier;
	editSteps |= _me->button() == Qt::RightButton && (_me->modifiers() & ctrlShift) == ctrlShift;
#endif

	if (editSteps && step >= 0)

	// when mouse button is pressed in pattern mode

	{
		// Dragging on continues what the click did: drawing from an empty step, erasing from a set one
		const bool enable = m_clip->noteAtStep(step) == nullptr;
		m_stepDrag = {_me->button(), step, step, enable};
		m_stepDrag.covered[step]; // never backed off from, so there is nothing to remember
		m_wheelSteps.reset();
		qApp->installEventFilter(this);

		// The whole drag is a single undo step
		m_clip->addJournalCheckPoint();
		m_clip->setStep(step, enable);
		stepsEdited();
	}
	else

	// if not in pattern mode, let parent class handle the event

	{
		ClipView::mousePressEvent( _me );
	}
}




void MidiClipView::mouseMoveEvent(QMouseEvent* me)
{
	if (!m_clip) { return; }
	if (m_stepDrag.button == Qt::NoButton)
	{
		ClipView::mouseMoveEvent(me);
		return;
	}
	if (!(me->buttons() & m_stepDrag.button))
	{
		// The release got lost
		endStepDrag();
		return;
	}

	// Keep going when the cursor leaves the row
	const QRect row = beatStepRowRect();
	if (row.isEmpty()) { return; }
	const int x = std::clamp(position(me).x(), row.left(), row.right());
	dragStepsTo(beatStepAt(QPoint(x, row.top())), me->modifiers());
}




void MidiClipView::mouseReleaseEvent(QMouseEvent* me)
{
	if (m_stepDrag.button != Qt::NoButton)
	{
		if (me->button() != m_stepDrag.button) { return; }
		endStepDrag();
	}
	ClipView::mouseReleaseEvent(me);
}




void MidiClipView::mouseDoubleClickEvent(QMouseEvent *_me)
{
	if (!m_clip) { return; }
	if (m_trackView->trackContainerView()->knifeMode()) { return; }

	if( _me->button() != Qt::LeftButton )
	{
		_me->ignore();
		return;
	}
	if( m_clip->type() == MidiClip::Type::MelodyClip || !fixedClips() )
	{
		openInPianoRoll();
	}
}




void MidiClipView::wheelEvent(QWheelEvent * we)
{
	if (!m_clip) { we->ignore(); return; }
	const auto pos = we->position().toPoint();
	const bool displayPattern = fixedClips() || pixelsPerBar() >= 96;
	const int step = m_clip->type() == MidiClip::Type::BeatClip && displayPattern
		? beatStepAt(pos)
		: -1;

	if (step >= 0)
	{
		Note * n = m_clip->noteAtStep( step );
		const int direction = m_wheelSteps.steps(we) * (we->inverted() ? -1 : 1);
		if (direction == 0)
		{
			we->accept();
			return;
		}
		if(!n && direction > 0)
		{
			n = m_clip->addStepNote( step );
			n->setVolume( 0 );
		}
		if( n != nullptr )
		{
			int vol = n->getVolume();
			if(direction > 0)
			{
				n->setVolume( qMin( 100, vol + 5 * direction ) );
			}
			else
			{
				n->setVolume( qMax( 0, vol + 5 * direction ) );
			}

			Engine::getSong()->setModified();
			emit m_clip->dataChanged();
			m_clip->updatePatternTrack();
		}
		we->accept();
	}
	else
	{
		ClipView::wheelEvent(we);
	}
}


//! A small tag in the top right corner, opposite to the clip's name
QRect MidiClipView::instanceLabelRect() const
{
	QFont labelFont = font();
	labelFont.setBold(true);
	const QFontMetrics metrics(labelFont);
	const int tagHeight = std::min(metrics.height(), height() - 2 * (BORDER_WIDTH + 1));
	const int available = width() - 2 * (BORDER_WIDTH + 1);
	const int tagWidth = std::min(std::max(metrics.horizontalAdvance(m_clip->instanceLabel()) + 8, tagHeight),
		std::max(available, 0));
	return QRect(width() - BORDER_WIDTH - 1 - tagWidth, BORDER_WIDTH + 1, tagWidth, tagHeight);
}


void MidiClipView::paintInstanceLabel(QPainter& painter, const QColor& color)
{
	const QRect tag = instanceLabelRect();
	if (tag.width() < 6 || tag.height() < 6) { return; }

	painter.save();
	QFont labelFont = font();
	labelFont.setBold(true);
	labelFont.setHintingPreference(QFont::PreferFullHinting);
	painter.setFont(labelFont);
	painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
	painter.setPen(QPen(color.lighter(130), 1));
	painter.setBrush(color.darker(300));
	painter.drawRoundedRect(QRectF(tag).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
	painter.setPen(textColor());
	painter.drawText(tag, Qt::AlignCenter,
		QFontMetrics(labelFont).elidedText(m_clip->instanceLabel(), Qt::ElideRight, tag.width() - 4));
	painter.restore();
}


static int computeNoteRange(int minKey, int maxKey)
{
	return (maxKey - minKey) + 1;
}

void MidiClipView::paintEvent( QPaintEvent * pe )
{
	if (!m_clip) { return; }
	QPainter painter( this );

	constexpr int MaxCachedClipWidth = 4096;
	const bool useCache = width() <= MaxCachedClipWidth;

	if (useCache && !needsUpdate() && !m_paintPixmap.isNull() && m_paintPixmap.size() == size())
	{
		painter.drawPixmap( 0, 0, m_paintPixmap );
		return;
	}

	setNeedsUpdate( false );

	QPainter cachePainter;
	if (useCache)
	{
		if (m_paintPixmap.isNull() || m_paintPixmap.size() != size())
		{
			m_paintPixmap = QPixmap(size());
		}
		cachePainter.begin(&m_paintPixmap);
	}
	else if (!m_paintPixmap.isNull())
	{
		m_paintPixmap = QPixmap();
	}

	QPainter& p = useCache ? cachePainter : painter;

	QColor c;
	bool const muted = m_clip->getTrack()->isMuted() || m_clip->isMuted();
	auto* pr = getGUI()->pianoRollIfCreated();
	bool current = pr && pr->currentMidiClip() == m_clip;
	bool beatClip = m_clip->type() == MidiClip::Type::BeatClip;

	if( beatClip )
	{
		// Do not paint PatternClips how we paint MidiClips
		c = patternClipBackground();
	}
	else
	{
		c = getColorForDisplay( painter.background().color() );
	}

	// invert the gradient for the background in the B&B editor
	QLinearGradient lingrad( 0, 0, 0, height() );
	lingrad.setColorAt( beatClip ? 0 : 1, c.darker( 300 ) );
	lingrad.setColorAt( beatClip ? 1 : 0, c );

	if (useCache)
	{
		beginClipPaint(p, m_paintPixmap, rect());
	}
	else
	{
		p.setClipRect(pe->rect().intersected(rect()));
	}

	const QRect fillArea = useCache ? rect() : pe->rect().intersected(rect());
	// paint a black rectangle under the clip to prevent glitches with transparent backgrounds
	p.fillRect(fillArea, QColor( 0, 0, 0 ));

	if( gradient() )
	{
		p.fillRect(fillArea, lingrad);
	}
	else
	{
		p.fillRect(fillArea, c);
	}

	// Check whether we will paint a text box and compute its potential height
	// This is needed so we can paint the notes underneath it.
	bool const drawName = !m_clip->name().isEmpty();
	bool const drawTextBox = !beatClip && drawName;

	// TODO Warning! This might cause problems if ClipView::paintTextLabel changes
	int textBoxHeight = 0;
	const int textTop = BORDER_WIDTH + 1;
	if (drawTextBox || (!beatClip && m_clip->isInstance()))
	{
		QFont labelFont = this->font();
		labelFont.setHintingPreference( QFont::PreferFullHinting );

		QFontMetrics fontMetrics(labelFont);
		textBoxHeight = fontMetrics.height() + 2 * textTop;
	}

	// Compute pixels per bar
	const int baseWidth = fixedClips() ? parentWidget()->width() - 2 * BORDER_WIDTH
						: width() - BORDER_WIDTH;
	const float pixelsPerBar = 1.0f * baseWidth / m_clip->length() * TimePos::ticksPerBar();

	const int offset = m_clip->startTimeOffset();

	// Length of one bar/beat in the [0,1] x [0,1] coordinate system
	const float tickLength = 1.0f / m_clip->length();

	const int x_base = BORDER_WIDTH;

	bool displayPattern = fixedClips() || (pixelsPerBar >= 96 && m_legacySEPattern);
	NoteVector const & noteCollection = m_clip->notes();

	// Beat clip paint event (on BB Editor)
	if (beatClip && displayPattern)
	{
		const int steps = std::max(1, m_clip->steps());
		const QRectF row = beatStepRowRect();
		const float cellWidth = row.width() / steps;

		// Gaps, borders and corner radii all scale down with the cell width
		// so the cells stay evenly spaced and readable no matter how many
		// steps there are or how the clip is sized. Groups of four get a
		// wider gap to keep long patterns easy to count.
		const float gap = std::clamp(cellWidth * 0.15f, 0.5f, 2.f);
		const float groupGap = std::clamp(cellWidth * 0.2f, gap * 0.5f, 3.f);
		const float radius = std::min({3.f, (cellWidth - gap) * 0.25f,
			static_cast<float>(row.height()) * 0.2f});

		const int playStep = Engine::getSong()->playMode() == Song::PlayMode::Pattern
			? Engine::getSong()->getPlayPos(Song::PlayMode::Pattern) * TimePos::stepsPerBar() / TimePos::ticksPerBar()
			: -1;

		p.setRenderHint(QPainter::Antialiasing);

		for (int it = 0; it < steps; it++)	// go through all the steps in the beat clip
		{
			float left = static_cast<float>(row.left()) + cellWidth * it;
			float right = left + cellWidth;
			left += it % StepsPerBeat == 0 ? groupGap : gap * 0.5f;
			right -= it % StepsPerBeat == StepsPerBeat - 1 ? groupGap : gap * 0.5f;
			const QRectF cell(left, row.top(), right - left, row.height());

			const Note* n = m_clip->noteAtStep(it);
			const QColor base = (it / StepsPerBeat) % 2 ? m_stepOffLightColor : m_stepOffColor;

			if (n)
			{
				// fade the active color in with the step's volume
				const float t = std::sqrt(n->getVolume() / 200.f);
				const auto mix = [t](int a, int b) { return static_cast<int>(a + t * (b - a)); };
				const QColor fill(mix(base.red(), m_stepOnColor.red()),
					mix(base.green(), m_stepOnColor.green()),
					mix(base.blue(), m_stepOnColor.blue()));
				p.setBrush(fill);
				// border keeps low-volume steps distinguishable from empty ones
				p.setPen(QPen(m_stepOnColor, std::clamp(cellWidth * 0.08f, 0.75f, 1.25f)));
			}
			else
			{
				p.setBrush(base);
				p.setPen(Qt::NoPen);
			}
			p.drawRoundedRect(cell, radius, radius);

			if (it == playStep)
			{
				const float hw = std::clamp(static_cast<float>(row.height()) * 0.06f, 1.f, 2.f);
				p.setBrush(Qt::NoBrush);
				p.setPen(QPen(m_stepHighlightColor, hw));
				p.drawRoundedRect(cell.adjusted(hw / 2, hw / 2, -hw / 2, -hw / 2), radius, radius);
			}
		} // end for loop

		p.setRenderHint(QPainter::Antialiasing, false);
		p.setPen(Qt::NoPen);

		// draw a transparent rectangle over muted clips
		if (muted)
		{
			p.setBrush(mutedBackgroundColor());
			p.setOpacity(0.5);
			p.drawRect(0, 0, width(), height());
		}
	}
	// Melody clip and Beat clip (on Song Editor) paint event
	else if
	(
		!noteCollection.empty() &&
			(m_clip->type() == MidiClip::Type::MelodyClip ||
			m_clip->type() == MidiClip::Type::BeatClip)
	)
	{
		// Compute the minimum and maximum key in the clip
		// so that we know how much there is to draw.
		int maxKey = std::numeric_limits<int>::min();
		int minKey = std::numeric_limits<int>::max();

		for (Note const * note : noteCollection)
		{
			int const key = note->key();
			maxKey = qMax( maxKey, key );
			minKey = qMin( minKey, key );
		}

		// If needed adjust the note range so that we always have paint a certain interval
		int const minimalNoteRange = 12; // Always paint at least one octave
		int const actualNoteRange = computeNoteRange(minKey, maxKey);

		if (actualNoteRange < minimalNoteRange)
		{
			int missingNumberOfNotes = minimalNoteRange - actualNoteRange;
			minKey = std::max(0, minKey - missingNumberOfNotes / 2);
			maxKey = maxKey + missingNumberOfNotes / 2;
			if (missingNumberOfNotes % 2 == 1)
			{
				// Put more range at the top to bias drawing towards the bottom
				++maxKey;
			}
		}

		int const adjustedNoteRange = computeNoteRange(minKey, maxKey);

		// Transform such that [0, 1] x [0, 1] paints in the correct area
		float distanceToTop = textBoxHeight;

		// This moves the notes smoothly under the text
		int widgetHeight = height();
		int fullyAtTopAtLimit = MINIMAL_TRACK_HEIGHT;
		int fullyBelowAtLimit = 4 * fullyAtTopAtLimit;
		if (widgetHeight <= fullyBelowAtLimit)
		{
			if (widgetHeight <= fullyAtTopAtLimit)
			{
				distanceToTop = 0;
			}
			else
			{
				float const a = 1. / (fullyAtTopAtLimit - fullyBelowAtLimit);
				float const b = - float(fullyBelowAtLimit) / (fullyAtTopAtLimit - fullyBelowAtLimit);
				float const scale = a * widgetHeight + b;
				distanceToTop = (1. - scale) * textBoxHeight;
			}
		}

		int const notesBorder = 4; // Border for the notes towards the top and bottom in pixels

		// The relevant painting code starts here
		p.save();

		p.translate(0., distanceToTop + notesBorder);
		p.scale(width(), height() - distanceToTop - 2 * notesBorder);

		// set colour based on mute status
		QColor noteFillColor = muted ? getMutedNoteFillColor().lighter(200)
									 : (c.lightness() > 175 ? getNoteFillColor().darker(400) : getNoteFillColor());
		QColor noteBorderColor = muted ? getMutedNoteBorderColor()
									   : (hasCustomColor() ? c.lighter(200) : getNoteBorderColor());

		bool const drawAsLines = height() < 64;
		if (drawAsLines)
		{
			p.setPen(noteFillColor);
		}
		else
		{
			p.setPen(noteBorderColor);
			p.setRenderHint(QPainter::Antialiasing);
		}

		// Needed for Qt5 although the documentation for QPainter::setPen(QColor) as it's used above
		// states that it should already set a width of 0.
		QPen pen = p.pen();
		pen.setWidth(0);
		p.setPen(pen);

		float const noteHeight = 1. / adjustedNoteRange;

		// scan through all the notes and draw them on the clip
		for (Note const * currentNote : noteCollection)
		{
			// Map to 0, 1, 2, ...
			int mappedNoteKey = currentNote->key() - minKey;
			int invertedMappedNoteKey = adjustedNoteRange - mappedNoteKey - 1;

			float const noteStartX = (currentNote->pos() + offset) * tickLength;
			float const noteLength = currentNote->length() * tickLength;

			float const noteStartY = invertedMappedNoteKey * noteHeight;

			QRectF noteRectF( noteStartX, noteStartY, noteLength, noteHeight);
			if (drawAsLines)
			{
				p.drawLine(QPointF(noteStartX, noteStartY + 0.5 * noteHeight),
					   QPointF(noteStartX + noteLength, noteStartY + 0.5 * noteHeight));
			}
			else
			{
				p.fillRect( noteRectF, noteFillColor );
				p.drawRect( noteRectF );
			}
		}

		p.restore();
	}

	// bar lines
	const int lineSize = 3;
	p.setPen( c.darker( 200 ) );

	for(float t = (offset % TimePos::ticksPerBar()) * pixelsPerBar / TimePos::ticksPerBar(); t < m_clip->length(); t += pixelsPerBar)
	{
		p.drawLine( x_base + t - 1,
				BORDER_WIDTH,
				x_base + t - 1,
				BORDER_WIDTH + lineSize );
		p.drawLine( x_base + t - 1,
				rect().bottom() - ( lineSize + BORDER_WIDTH ),
				x_base + t - 1,
				rect().bottom() - BORDER_WIDTH );
	}

	// clip name
	if (drawTextBox)
	{
		paintTextLabel(m_clip->name(), p, m_clip->isInstance() ? instanceLabelRect().width() : 0);
	}

	if( !( fixedClips() && beatClip ) )
	{
		paintClipFrame(p, rect(), c, current);
	}

	if (m_clip->isInstance()) { paintInstanceLabel(p, c); }

	// draw the 'muted' pixmap only if the clip was manually muted
	if( m_clip->isMuted() )
	{
		const int spacing = BORDER_WIDTH;
		const int size = 14;
		p.drawPixmap( spacing, height() - ( size + spacing ),
			embed::getIconPixmap( "muted", size, size ) );
	}
	
	if (m_marker)
	{
		p.setPen(markerColor());
		p.drawLine(m_markerPos, rect().bottom(), m_markerPos, rect().top());
	}

	if (useCache)
	{
		cachePainter.end();
		painter.drawPixmap( 0, 0, m_paintPixmap );
	}
}


bool MidiClipView::destructiveSplitClip(const TimePos pos)
{
	const TimePos splitPos = m_initialClipPos + pos;
	const TimePos internalSplitPos = pos - m_clip->startTimeOffset();

	// Don't split if we slid off the Clip or if we're on the clip's start/end
	// Cutting at exactly the start/end position would create a zero length
	// clip (bad), and a clip the same length as the original one (pointless).
	if (splitPos <= m_initialClipPos || splitPos >= m_initialClipEnd) { return false; }

	Track* track = m_clip->getTrack();
	track->addJournalCheckPoint();
	JournallingGuard trackGuard(track, false);

	auto leftClip = m_clip->clone();
	leftClip->clearNotes();
	auto rightClip =  m_clip->clone();
	rightClip->clearNotes();

	for (Note const* note : m_clip->notes())
	{
		if (note->pos() >= internalSplitPos)
		{
			auto movedNote = Note{*note};
			movedNote.setPos(note->pos() - internalSplitPos);
			rightClip->addNote(movedNote, false);
		}
		else if (note->endPos() > internalSplitPos)
		{
			auto movedNote = Note{*note};
			movedNote.setPos(0);
			movedNote.setLength(note->endPos() - internalSplitPos);
			rightClip->addNote(movedNote, false);
		}
	}

	for (Note const* note : m_clip->notes())
	{
		if (note->endPos() <= internalSplitPos)
		{
			leftClip->addNote(*note, false);
		}
		else if (note->pos() < internalSplitPos)
		{
			auto movedNote = Note{*note};
			movedNote.setLength(internalSplitPos - note->pos());
			leftClip->addNote(movedNote, false);
		}
	}

	leftClip->movePosition(m_initialClipPos);
	leftClip->setAutoResize(false);
	leftClip->changeLength(splitPos - m_initialClipPos);
	leftClip->setStartTimeOffset(m_clip->startTimeOffset());

	rightClip->movePosition(splitPos);
	rightClip->setAutoResize(false);
	rightClip->changeLength(m_initialClipEnd - splitPos);
	rightClip->setStartTimeOffset(0);

	remove();
	return true;
}


} // namespace lmms::gui
