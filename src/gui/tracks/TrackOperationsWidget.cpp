/*
 * TrackOperationsWidget.cpp - implementation of TrackOperationsWidget class
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "TrackOperationsWidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QMenu>

#include "BounceToAudio.h"
#include "TrackQuickActions.h"
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QTimer>

#include "AutomatableButton.h"
#include "AutomationClip.h"
#include "AutomationTrackView.h"
#include "ColorChooser.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "Engine.h"
#include "InlineAutomationOverlay.h"
#include "InstrumentTrackView.h"
#include "lmms_math.h"
#include "KeyboardShortcuts.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "StringPairDrag.h"
#include "Track.h"
#include "TrackContainerView.h"
#include "TrackGrip.h"
#include "TrackView.h"

namespace lmms::gui
{

TrackOperationsWidget::TrackOperationsWidget(TrackView* parent)
	: QWidget(parent)
	, m_trackView(parent)
{
	setToolTip(tr("Press <%1> while clicking on move-grip "
				"to begin a new drag'n'drop action." ).arg(UI_COPY_KEY) );

	setObjectName( "automationEnabled" );

	auto layout = new QHBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	layout->setAlignment(Qt::AlignTop);

	m_trackGrip = new TrackGrip(m_trackView->getTrack(), this);
	layout->addWidget(m_trackGrip);

	// This widget holds the remove (X), track menu dropdown, and mute/solo
	// buttons in a layout.
	auto operationsWidget = new QWidget(this);
	auto operationsLayout = new QHBoxLayout(operationsWidget);
	operationsLayout->setContentsMargins(2, 6, 0, 6);
	operationsLayout->setSpacing(2);

	m_removeBtn = new QPushButton(operationsWidget);
	m_removeBtn->setObjectName("btn-track-remove");
	m_removeBtn->setFocusPolicy(Qt::NoFocus);
	m_removeBtn->setToolTip(tr("Remove this track (Shift+click to skip confirmation)"));
	m_removeBtn->setCursor(Qt::PointingHandCursor);
	m_removeBtn->installEventFilter(this);
	connect(m_removeBtn, &QPushButton::clicked, this, &TrackOperationsWidget::onRemoveButtonClicked);

	m_trackOps = new QPushButton(operationsWidget);
	m_trackOps->setObjectName("btn-track-menu");
	m_trackOps->setFocusPolicy( Qt::NoFocus );
	m_trackOps->setToolTip(trackSupportsEffects(m_trackView->getTrack())
		? tr("Track actions (double-click to add effect)")
		: tr("Actions"));
	m_trackOps->setCursor(Qt::PointingHandCursor);
	m_trackOps->installEventFilter(this);
	connect(m_trackOps, &QPushButton::clicked, this, &TrackOperationsWidget::openTrackOpsMenu);

	m_muteBtn = new AutomatableButton(operationsWidget, tr("Mute"));
	m_muteBtn->setCheckable(true);
	m_muteBtn->setToolTip(tr("Mute"));
	m_muteBtn->setObjectName("btn-mute");
	m_soloBtn = new AutomatableButton(operationsWidget, tr("Solo"));
	m_soloBtn->setCheckable(true);
	m_soloBtn->setToolTip(tr("Solo"));
	m_soloBtn->setObjectName("btn-solo");

	operationsLayout->addWidget(m_removeBtn);
	operationsLayout->addWidget(m_trackOps);
	operationsLayout->addWidget(m_muteBtn);
	operationsLayout->addWidget(m_soloBtn);

	layout->addWidget(operationsWidget, 0, Qt::AlignTop | Qt::AlignLeading);

	connect( this, SIGNAL(trackRemovalScheduled(lmms::gui::TrackView*)),
			m_trackView->trackContainerView(),
				SLOT(deleteTrackView(lmms::gui::TrackView*)),
							Qt::QueuedConnection );

	connect( m_trackView->getTrack()->getMutedModel(), SIGNAL(dataChanged()),
			this, SLOT(update()));

	connect(m_trackView->getTrack(), SIGNAL(colorChanged()), this, SLOT(update()));
}


/*! \brief Respond to trackOperationsWidget mouse events
 *
 *  If it's the left mouse button, and Ctrl is held down, and we're
 *  not a Pattern Editor track, then start a new drag event to
 *  copy this track.
 *
 *  Otherwise, ignore all other events.
 *
 *  \param me The mouse event to respond to.
 */
void TrackOperationsWidget::mousePressEvent( QMouseEvent * me )
{
	if (me->button() == Qt::LeftButton && me->modifiers() & KBD_COPY_MODIFIER &&
		m_trackView->getTrack()->type() != Track::Type::Pattern)
	{
		DataFile dataFile( DataFile::Type::DragNDropData );
		m_trackView->getTrack()->saveState( dataFile, dataFile.content() );
		new StringPairDrag( QString( "track_%1" ).arg(
					static_cast<int>(m_trackView->getTrack()->type()) ),
			dataFile.toString(), m_trackView->getTrackSettingsWidget()->grab(),
									this );
	}
	else if( me->button() == Qt::LeftButton )
	{
		// track-widget (parent-widget) initiates track-move
		me->ignore();
	}
}


void TrackOperationsWidget::paintEvent(QPaintEvent*)
{
	QPainter p( this );

	p.fillRect(rect(), palette().brush(QPalette::Window));
}


bool TrackOperationsWidget::confirmRemoval()
{
	bool needConfirm = ConfigManager::inst()->value("ui", "trackdeletionwarning", "1").toInt();
	if (!needConfirm){ return true; }
	
	QString messageRemoveTrack = tr("After removing a track, it can not "
					"be recovered. Are you sure you want to remove track \"%1\"?")
					.arg(m_trackView->getTrack()->name());
	QString messageTitleRemoveTrack = tr("Confirm removal");
	QString askAgainText = tr("Don't ask again");
	auto askAgainCheckBox = new QCheckBox(askAgainText, nullptr);
	auto onCheckedStateChanged = [](auto state){
		// Invert button state, if it's checked we *shouldn't* ask again
		ConfigManager::inst()->setValue("ui", "trackdeletionwarning", state != Qt::Unchecked ? "0" : "1");
	};

#if (QT_VERSION >= QT_VERSION_CHECK(6, 7, 0))
	connect(askAgainCheckBox, &QCheckBox::checkStateChanged, onCheckedStateChanged);
#else
	connect(askAgainCheckBox, &QCheckBox::stateChanged, onCheckedStateChanged);
#endif

	QMessageBox mb;
	mb.setText(messageRemoveTrack);
	mb.setWindowTitle(messageTitleRemoveTrack);
	mb.setIcon(QMessageBox::Warning);
	mb.addButton(QMessageBox::Cancel);
	mb.addButton(QMessageBox::Ok);
	mb.setCheckBox(askAgainCheckBox);
	mb.setDefaultButton(QMessageBox::Cancel);

	QPointer<TrackOperationsWidget> self(this);
	return mb.exec() == QMessageBox::Ok && !self.isNull();
}


void TrackOperationsWidget::cloneTrack()
{
	TrackContainerView *tcView = m_trackView->trackContainerView();

	Track *newTrack = m_trackView->getTrack()->clone();
	TrackView *newTrackView = tcView->createTrackView( newTrack );

	int index = tcView->trackViews().indexOf( m_trackView );
	int i = tcView->trackViews().size();
	while ( i != index + 1 )
	{
		tcView->moveTrackView( newTrackView, i - 1 );
		i--;
	}

	if (m_soloBtn->model()->value())
	{
		// if this track was solo, make the new track the new solo
		newTrack->toggleSolo();
	}
}


void TrackOperationsWidget::clearTrack()
{
	Track * t = m_trackView->getTrack();
	t->addJournalCheckPoint();
	t->lock();
	t->deleteClips();
	t->unlock();
}


void TrackOperationsWidget::removeTrack()
{
	removeTrackInternal(false);
}


void TrackOperationsWidget::onRemoveButtonClicked()
{
	const bool skipConfirm = m_shiftRemovePending
		|| (QApplication::keyboardModifiers() & Qt::ShiftModifier);
	m_shiftRemovePending = false;
	removeTrackInternal(skipConfirm);
}


void TrackOperationsWidget::removeTrackInternal(bool skipConfirm)
{
	if (m_removalScheduled) { return; }

	QPointer<TrackOperationsWidget> self(this);
	if (!skipConfirm && !confirmRemoval())
	{
		return;
	}
	if (!self || m_removalScheduled) { return; }

	m_removalScheduled = true;
	emit trackRemovalScheduled(m_trackView);
}

void TrackOperationsWidget::selectTrackColor()
{
	const auto newColor = ColorChooser{this}
		.withPalette(ColorChooser::Palette::Track)
		->getColor(m_trackView->getTrack()->color().value_or(Qt::white));

	if (!newColor.isValid()) { return; }

	const auto track = m_trackView->getTrack();
	track->addJournalCheckPoint();
	track->setColor(newColor);
	Engine::getSong()->setModified();
}

void TrackOperationsWidget::resetTrackColor()
{
	auto track = m_trackView->getTrack();
	track->addJournalCheckPoint();
	track->setColor(std::nullopt);
	Engine::getSong()->setModified();
}

void TrackOperationsWidget::randomizeTrackColor()
{
	QColor buffer = ColorChooser::getPalette(ColorChooser::Palette::Track)[fastRand(48)];
	auto track = m_trackView->getTrack();
	track->addJournalCheckPoint();
	track->setColor(buffer);
	Engine::getSong()->setModified();
}

void TrackOperationsWidget::resetClipColors()
{
	auto track = m_trackView->getTrack();
	track->addJournalCheckPoint();
	for (auto clip : track->getClips())
	{
		clip->setColor(std::nullopt);
	}
	Engine::getSong()->setModified();
}


QMenu* TrackOperationsWidget::getTrackOpsMenu()
{
	if (!m_toMenu)
	{
		m_toMenu = new QMenu(this);
		connect(m_toMenu, SIGNAL(aboutToShow()), this, SLOT(updateMenu()));
		m_toMenu->installEventFilter(this);
	}
	return m_toMenu;
}


bool TrackOperationsWidget::eventFilter(QObject* watched, QEvent* event)
{
	if (watched == m_removeBtn)
	{
		if (event->type() == QEvent::MouseButtonPress)
		{
			auto* me = static_cast<QMouseEvent*>(event);
			m_shiftRemovePending = (me->button() == Qt::LeftButton)
				&& ((me->modifiers() & Qt::ShiftModifier) != 0);
		}
		else if (event->type() == QEvent::MouseButtonRelease)
		{
			auto* me = static_cast<QMouseEvent*>(event);
			const bool inside = m_removeBtn->rect().contains(position(me));
			m_shiftRemovePending = inside
				&& (me->button() == Qt::LeftButton)
				&& (m_shiftRemovePending || ((me->modifiers() & Qt::ShiftModifier) != 0));
		}
		else if (event->type() == QEvent::Leave)
		{
			if (!(QApplication::mouseButtons() & Qt::LeftButton))
			{
				m_shiftRemovePending = false;
			}
		}
	}
	else if (m_toMenu && watched == m_toMenu
		&& (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick))
	{
		auto* me = static_cast<QMouseEvent*>(event);
		if (me->button() == Qt::LeftButton)
		{
			const QPoint localInMenuBtn = m_trackOps->mapFromGlobal(globalPosition(me));
			if (m_trackOps->rect().contains(localInMenuBtn))
			{
				const bool isDoubleClick = event->type() == QEvent::MouseButtonDblClick
					|| (m_lastMenuClick.isValid() && m_lastMenuClick.elapsed() <= QApplication::doubleClickInterval());
				m_lastMenuClick.invalidate();
				m_toMenu->close();
				if (isDoubleClick && trackSupportsEffects(m_trackView->getTrack()))
				{
					QTimer::singleShot(0, this, &TrackOperationsWidget::quickAddEffect);
				}
				return true;
			}
		}
	}
	else if (watched == m_trackOps && event->type() == QEvent::MouseButtonDblClick)
	{
		auto* me = static_cast<QMouseEvent*>(event);
		if (me->button() == Qt::LeftButton && trackSupportsEffects(m_trackView->getTrack()))
		{
			m_lastMenuClick.invalidate();
			if (m_toMenu && m_toMenu->isVisible()) { m_toMenu->close(); }
			QTimer::singleShot(0, this, &TrackOperationsWidget::quickAddEffect);
			return true;
		}
	}
	return QWidget::eventFilter(watched, event);
}


void TrackOperationsWidget::openTrackOpsMenu()
{
	m_lastMenuClick.restart();
	getTrackOpsMenu()->popup(m_trackOps->mapToGlobal(QPoint(0, m_trackOps->height())));
}


void TrackOperationsWidget::addAutomationTrack()
{
	if (SongEditor::abletonStyleAutomationEnabled()
		&& !m_trackView->trackContainerView()->fixedClips()
		&& m_trackView->getTrack()->supportsInlineAutomation())
	{
		QPointer<Track> track(m_trackView->getTrack());
		if (!track) { return; }
		TrackAutomationDialog dialog(track, m_trackView->window());
		dialog.setWindowTitle(tr("Automation — %1").arg(track->name()));
		if (dialog.exec() == QDialog::Accepted && dialog.selectedModel() && track)
		{
			showInlineAutomationForModel(dialog.selectedModel(), track);
		}
		return;
	}
	quickAddAutomationTrack(m_trackView);
}


void TrackOperationsWidget::quickAddEffect()
{
	quickAddEffectToTrack(m_trackView);
}


void TrackOperationsWidget::updateMenu()
{
	QMenu * toMenu = getTrackOpsMenu();
	toMenu->clear();
	auto track = m_trackView->getTrack();
	bool addedQuickActions = false;
	if (track->type() != Track::Type::Automation && track->type() != Track::Type::HiddenAutomation)
	{
		if (SongEditor::abletonStyleAutomationEnabled() && !m_trackView->trackContainerView()->fixedClips())
		{
			toMenu->addAction(embed::getIcon("add_automation"),
				tr("Add automation…"),
				this, &TrackOperationsWidget::addAutomationTrack);
			QMenu* autoMenu = toMenu->addMenu(embed::getIcon("automation"), tr("Automation"));
			populateInlineAutomationMenu(autoMenu, m_trackView);
		}
		else
		{
			toMenu->addAction(embed::getIcon("add_automation"),
				tr("Add automation track…"),
				this, &TrackOperationsWidget::addAutomationTrack);
		}
		addedQuickActions = true;
	}
	if (QMenu* fxMenu = buildQuickAddEffectMenu(m_trackView, toMenu))
	{
		toMenu->addMenu(fxMenu);
		addedQuickActions = true;
	}
	if (addedQuickActions)
	{
		toMenu->addSeparator();
	}
	if (track->trackContainer() == Engine::getSong()
		&& (track->type() == Track::Type::Instrument || track->type() == Track::Type::Sample
			|| track->type() == Track::Type::Pattern))
	{
		toMenu->addAction(tr("Bounce to audio"), this, [this] { bounceToAudio(m_trackView); });
		if (track->type() != Track::Type::Sample)
		{
			toMenu->addAction(tr("Freeze (replace with audio, unfreeze later)"), this, [this] { freezeTrack(m_trackView); });
		}
	}
	if (auto sampleTrack = dynamic_cast<SampleTrack*>(track); sampleTrack && !sampleTrack->frozenFrom().isEmpty())
	{
		toMenu->addAction(tr("Unfreeze (back to \"%1\")").arg(sampleTrack->frozenFrom()), this,
			[this] { unfreezeTrack(m_trackView); });
	}

	toMenu->addAction( embed::getIcon("edit_copy"),
						tr( "Clone this track" ),
						this, SLOT(cloneTrack()));
	toMenu->addAction( embed::getIcon("cancel"),
						tr( "Remove this track" ),
						this, SLOT(removeTrack()));

	if( ! m_trackView->trackContainerView()->fixedClips() )
	{
		toMenu->addAction( tr( "Clear this track" ), this, SLOT(clearTrack()));
	}
	if (QMenu *mixerMenu = m_trackView->createMixerMenu(tr("Channel %1: %2"), tr("Assign to new Mixer Channel")))
	{
		toMenu->addMenu(mixerMenu);
	}

	if (auto trackView = dynamic_cast<InstrumentTrackView*>(m_trackView))
	{
		toMenu->addSeparator();
		toMenu->addMenu(trackView->midiMenu());
	}
	if( dynamic_cast<AutomationTrackView *>( m_trackView ) )
	{
		toMenu->addAction( tr( "Turn all recording on" ), this, SLOT(recordingOn()));
		toMenu->addAction( tr( "Turn all recording off" ), this, SLOT(recordingOff()));
	}

	toMenu->addSeparator();

	QMenu* colorMenu = toMenu->addMenu(tr("Track color"));
	colorMenu->setIcon(embed::getIcon("colorize"));
	colorMenu->addAction(tr("Change"), this, SLOT(selectTrackColor()));
	colorMenu->addAction(tr("Reset"), this, SLOT(resetTrackColor()));
	colorMenu->addAction(tr("Pick random"), this, SLOT(randomizeTrackColor()));
	colorMenu->addSeparator();
	colorMenu->addAction(tr("Reset clip colors"), this, SLOT(resetClipColors()));
}


void TrackOperationsWidget::toggleRecording( bool on )
{
	auto atv = dynamic_cast<AutomationTrackView*>(m_trackView);
	if( atv )
	{
		for( Clip * clip : atv->getTrack()->getClips() )
		{
			auto ap = dynamic_cast<AutomationClip*>(clip);
			if( ap ) { ap->setRecording( on ); }
		}
		atv->update();
	}
}


void TrackOperationsWidget::recordingOn()
{
	toggleRecording( true );
}


void TrackOperationsWidget::recordingOff()
{
	toggleRecording( false );
}


} // namespace lmms::gui
