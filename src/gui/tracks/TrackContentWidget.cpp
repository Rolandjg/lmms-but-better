/*
 * TrackContentWidget.cpp - implementation of TrackContentWidget class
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

#include "TrackContentWidget.h"

#include <set>

#include <QApplication>
#include <QContextMenuEvent>
#include <QMenu>
#include <QPainter>
#include <QPaintEvent>
#include <QPixmapCache>
#include <QProgressDialog>

#include "AutomationClip.h"
#include "Clipboard.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "InlineAutomationOverlay.h"
#include "KeyboardShortcuts.h"
#include "MidiClip.h"
#include "PatternEditor.h"
#include "PatternStore.h"
#include "ProjectJournal.h"
#include "SampleClip.h"
#include "Song.h"
#include "SongEditor.h"
#include "StringPairDrag.h"
#include "TrackContainerView.h"
#include "ClipView.h"
#include "TrackView.h"

namespace lmms::gui
{

//! @brief Alternate between a darker and a lighter background color every 4 bars
const int BARS_PER_GROUP = 4;

//! Lines between bars will disappear if zoomed too far out (i.e. if there are less than 4 pixels between lines)
const int MIN_PIXELS_BETWEEN_LINES = 4;

TrackContentWidget::TrackContentWidget( TrackView * parent ) :
	QWidget( parent ),
	m_trackView( parent ),
	m_darkerColor( Qt::SolidPattern ),
	m_lighterColor( Qt::SolidPattern ),
	m_coarseGridColor( Qt::SolidPattern ),
	m_fineGridColor( Qt::SolidPattern ),
	m_horizontalColor( Qt::SolidPattern ),
	m_embossColor( Qt::SolidPattern ),
	m_coarseGridWidth(2),
	m_fineGridWidth(1),
	m_horizontalWidth(1),
	m_embossWidth(0),
	m_embossOffset(0)
{
	setAcceptDrops( true );
	setFocusPolicy(Qt::ClickFocus);

	// Update background if snap size changes
	connect(getGUI()->songEditor()->m_editor->snappingModel(), &Model::dataChanged,
			this, &TrackContentWidget::updateBackground);

	// Also update background if proportional snap is enabled/disabled
	connect(getGUI()->songEditor()->m_editor, &SongEditor::proportionalSnapChanged,
			this, &TrackContentWidget::updateBackground);

	if (parent && !parent->trackContainerView()->fixedClips()
		&& parent->getTrack() && parent->getTrack()->supportsInlineAutomation())
	{
		m_inlineAutomationOverlay = new InlineAutomationOverlay(parent, this);
		m_inlineAutomationOverlay->setGeometry(rect());
	}
}




void TrackContentWidget::updateBackground()
{
	m_backgroundDirty = true;
	// Force redraw
	update();
}




//! Maximum width of the cached background tile pixmap. Above this zoom level, paint the visible rect directly
//! so deep zoom never allocates multi-megapixel background pixmaps.
constexpr int MAX_CACHED_BG_WIDTH = 4096;

void TrackContentWidget::rebuildBackground()
{
	m_backgroundDirty = false;
	const int h = height();
	if (h <= 0) { return; }

	// use snapSize to determine number of lines to draw
	const float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();

	const TrackContainerView * tcv = m_trackView->trackContainerView();

	// Assume even-pixels-per-bar. Makes sense, should be like this anyways
	const int ppb = static_cast<int>( tcv->pixelsPerBar() );
	if (ppb <= 0) { return; }

	const qint64 tileWidth = static_cast<qint64>(ppb) * BARS_PER_GROUP * 2;
	if (tileWidth > MAX_CACHED_BG_WIDTH)
	{
		m_background = QPixmap();
		return;
	}

	// Coarse grid appears every bar (less frequently if quantization > 1 bar)
	const float coarseGridResolution = (snapSize >= 1) ? snapSize : 1;
	// Fine grid appears within bars
	float fineGridResolution = snapSize;
	// Increase fine grid resolution (size between lines) if it results in less than
	// 4 pixels between each line to avoid cluttering
	const float pixelsBetweenLines = ppb * snapSize;
	if (pixelsBetweenLines < MIN_PIXELS_BETWEEN_LINES) {
		// Scale fineGridResolution so that there are enough pixels between lines
		// scaleFactor should be a power of 2
		const int scaleFactor = 1 << static_cast<int>( std::ceil( std::log2( MIN_PIXELS_BETWEEN_LINES / pixelsBetweenLines ) ) );
		fineGridResolution *= scaleFactor;
	}

	const int w = ppb * BARS_PER_GROUP;
	// Share the rendered background tile across tracks with identical grid geometry & solid colors
	const bool cacheable = m_darkerColor.style() == Qt::SolidPattern
		&& m_lighterColor.style() == Qt::SolidPattern
		&& m_coarseGridColor.style() == Qt::SolidPattern
		&& m_fineGridColor.style() == Qt::SolidPattern
		&& m_horizontalColor.style() == Qt::SolidPattern
		&& m_embossColor.style() == Qt::SolidPattern;
	QString cacheKey;
	if (cacheable)
	{
		cacheKey = QStringLiteral("tcw_bg:%1x%2:%3:%4:%5:%6:%7:%8:%9:%10:%11:%12:%13:%14:%15")
			.arg(w).arg(h)
			.arg(QString::number(coarseGridResolution, 'g', 6), QString::number(fineGridResolution, 'g', 6))
			.arg(m_darkerColor.color().rgba(), 0, 16)
			.arg(m_lighterColor.color().rgba(), 0, 16)
			.arg(m_coarseGridColor.color().rgba(), 0, 16)
			.arg(m_fineGridColor.color().rgba(), 0, 16)
			.arg(m_horizontalColor.color().rgba(), 0, 16)
			.arg(m_embossColor.color().rgba(), 0, 16)
			.arg(m_coarseGridWidth).arg(m_fineGridWidth).arg(m_horizontalWidth).arg(m_embossWidth)
			.arg(m_embossOffset);
		if (QPixmapCache::find(cacheKey, &m_background))
		{
			return;
		}
	}

	m_background = QPixmap( w * 2, h );
	QPainter pmp( &m_background );

	pmp.fillRect( 0, 0, w, h, darkerColor() );
	pmp.fillRect( w, 0, w , h, lighterColor() );

	// draw lines
	// draw fine grid
	pmp.setPen( QPen( fineGridColor(), fineGridWidth() ) );
	for (float x = 0; x < w * 2; x += ppb * fineGridResolution)
	{
		pmp.drawLine( QLineF( x, 0.0, x, h ) );
	}

	// draw coarse grid
	pmp.setPen( QPen( coarseGridColor(), coarseGridWidth() ) );
	for (float x = 0; x <= w * 2; x += ppb * coarseGridResolution)
	{
		pmp.drawLine( QLineF( x, 0.0, x, h ) );
	}

	pmp.setPen( QPen( embossColor(), embossWidth() ) );
	for (float x = (coarseGridWidth() + embossOffset()); x < w * 2; x += ppb * coarseGridResolution)
	{
		pmp.drawLine( QLineF( x, 0.0, x, h ) );
	}

	// draw horizontal line
	pmp.setPen( QPen( horizontalColor(), horizontalWidth() ) );
	pmp.drawLine(0, h - (horizontalWidth() + 1) / 2, w * 2, h - (horizontalWidth() + 1) / 2);

	pmp.end();

	if (cacheable)
	{
		QPixmapCache::insert(cacheKey, m_background);
	}
}




void TrackContentWidget::addClipView( ClipView * clipv )
{
	Clip * clip = clipv ? clipv->getClip() : nullptr;
	if (!clip) { return; }

	m_clipViews.push_back( clipv );

	clip->saveJournallingState( false );
	changePosition();
	clip->restoreJournallingState();

	if (m_inlineAutomationOverlay && m_inlineAutomationOverlay->isVisible())
	{
		m_inlineAutomationOverlay->raise();
	}
}




void TrackContentWidget::removeClipView( ClipView * clipv )
{
	clipViewVector::iterator it = std::find( m_clipViews.begin(),
						m_clipViews.end(),
						clipv );
	if( it != m_clipViews.end() )
	{
		m_clipViews.erase( it );
		Engine::getSong()->setModified();
	}
}




bool TrackContentWidget::hasClipView(const Clip* clip) const
{
	if (!clip) { return false; }
	for (ClipView* clipView : m_clipViews)
	{
		if (clipView && clipView->getClip() == clip)
		{
			return true;
		}
	}
	return false;
}




void TrackContentWidget::update()
{
	for (const auto& clipView : m_clipViews)
	{
		clipView->setFixedHeight(height() - 1);
		clipView->update();
	}
	if (m_inlineAutomationOverlay)
	{
		m_inlineAutomationOverlay->setGeometry(rect());
		if (m_inlineAutomationOverlay->isVisible())
		{
			m_inlineAutomationOverlay->raise();
			m_inlineAutomationOverlay->update();
		}
	}
	QWidget::update();
}




void TrackContentWidget::changePosition( const TimePos & newPos )
{
	if (m_trackView->trackContainerView() == getGUI()->patternEditor()->m_editor)
	{
		const int curPattern = Engine::patternStore()->currentPattern();
		setUpdatesEnabled( false );

		// first show clip for current pattern...
		for (const auto& clipView : m_clipViews)
		{
			Clip* clip = clipView ? clipView->getClip() : nullptr;
			if (!clip) { continue; }
			if (clip->startPosition().getBar() == curPattern)
			{
				clipView->move(0, clipView->y());
				clipView->raise();
				clipView->show();
			}
			else { clipView->lower(); }
		}
		// ...then hide others to avoid flickering
		for (const auto& clipView : m_clipViews)
		{
			Clip* clip = clipView ? clipView->getClip() : nullptr;
			if (!clip) { continue; }
			if (clip->startPosition().getBar() != curPattern) { clipView->hide(); }
		}
		setUpdatesEnabled( true );
		return;
	}

	const TimePos begin = newPos < 0 ? m_trackView->trackContainerView()->currentPosition() : newPos;
	const float ppb = m_trackView->trackContainerView()->pixelsPerBar();

	setUpdatesEnabled(false);
	for (ClipView* clipView : m_clipViews)
	{
		Clip* clip = clipView ? clipView->getClip() : nullptr;
		if (!clip) { continue; }

		const auto rawX = static_cast<qint64>(std::llround(
			static_cast<double>(clip->startPosition().getTicks() - begin.getTicks()) * ppb / TimePos::ticksPerBar()));
		const auto xPos = static_cast<int>(std::clamp<qint64>(rawX, -QWIDGETSIZE_MAX, QWIDGETSIZE_MAX));
		clipView->move(xPos, clipView->y());
		if (!clipView->isVisible())
		{
			clipView->show();
		}
	}
	setUpdatesEnabled(true);

	if (m_inlineAutomationOverlay && m_inlineAutomationOverlay->isVisible())
	{
		m_inlineAutomationOverlay->raise();
		m_inlineAutomationOverlay->update();
	}

	updateBackground();
}




TimePos TrackContentWidget::getPosition( int mouseX )
{
	TrackContainerView * tv = m_trackView->trackContainerView();
	return TimePos(tv->currentPosition().getTicks() +
		static_cast<tick_t>(static_cast<double>(mouseX) * TimePos::ticksPerBar() / tv->pixelsPerBar()));
}




void TrackContentWidget::dragEnterEvent( QDragEnterEvent * dee )
{
	if (SongEditor::abletonStyleAutomationEnabled()
		&& !m_trackView->trackContainerView()->fixedClips()
		&& getTrack()->supportsInlineAutomation()
		&& StringPairDrag::processDragEnterEvent(dee, QStringLiteral("automatable_model")))
	{
		return;
	}

	TimePos clipPos = getPosition(position(dee).x());
	if( canPasteSelection( clipPos, dee ) == false )
	{
		dee->ignore();
	}
	else
	{
		StringPairDrag::processDragEnterEvent( dee, "clip_" +
						QString::number( static_cast<int>(getTrack()->type()) ) );
	}
}




bool TrackContentWidget::canPasteSelection( TimePos clipPos, const QDropEvent* de )
{
	const QMimeData * mimeData = de->mimeData();

	// If the source of the DropEvent is the current instance of LMMS we don't allow pasting in the same bar
	// if it's another instance of LMMS we allow it
	return de->source()
		? canPasteSelection( clipPos, mimeData )
		: canPasteSelection( clipPos, mimeData, true );
}

bool TrackContentWidget::canPasteSelection( TimePos clipPos, const QMimeData* md , bool allowSameBar )
{
	// For decodeKey() and decodeValue()
	using namespace Clipboard;

	Track * t = getTrack();
	QString type = decodeKey( md );
	QString value = decodeValue( md );

	// We can only paste into tracks of the same type
	if (type != ("clip_" + QString::number(static_cast<int>(t->type()))))
	{
		return false;
	}

	// value contains XML needed to reconstruct Clips and place them
	DataFile dataFile( value.toUtf8() );

	// Extract the metadata and which Clip was grabbed
	QDomElement metadata = dataFile.content().firstChildElement( "copyMetadata" );
	QDomAttr clipPosAttr = metadata.attributeNode( "grabbedClipPos" );
	TimePos grabbedClipPos = clipPosAttr.value().toInt();
	TimePos grabbedClipBar = TimePos( grabbedClipPos.getBar(), 0 );

	// Extract the track index that was originally clicked
	QDomAttr tiAttr = metadata.attributeNode( "initialTrackIndex" );
	const int initialTrackIndex = tiAttr.value().toInt();

	// Get the current track's index
	const TrackContainer::TrackList& tracks = t->trackContainer()->tracks();
	const auto currentTrackIt = std::find(tracks.begin(), tracks.end(), t);
	const int currentTrackIndex = currentTrackIt != tracks.end() ? std::distance(tracks.begin(), currentTrackIt) : -1;

	// Don't paste if we're on the same bar and allowSameBar is false
	auto sourceTrackContainerId = metadata.attributeNode( "trackContainerId" ).value().toUInt();
	if( !allowSameBar && sourceTrackContainerId == t->trackContainer()->id() &&
			clipPos == grabbedClipBar && currentTrackIndex == initialTrackIndex )
	{
		return false;
	}

	// Extract the clip data
	QDomElement clipParent = dataFile.content().firstChildElement("clips");
	QDomNodeList clipNodes = clipParent.childNodes();

	// If we are pasting into the PatternEditor, only a single Clip is allowed to be pasted
	// so we don't have the unexpected behavior of pasting on different PatternTracks
	if (m_trackView->trackContainerView()->fixedClips() == true &&
			clipNodes.length() > 1)
	{
		return false;
	}

	// Determine if all the Clips will land on a valid track
	for( int i = 0; i < clipNodes.length(); i++ )
	{
		QDomElement clipElement = clipNodes.item( i ).toElement();
		int trackIndex = clipElement.attributeNode( "trackIndex" ).value().toInt();
		int finalTrackIndex = trackIndex + currentTrackIndex - initialTrackIndex;

		// Track must be in TrackContainer's tracks
		if (finalTrackIndex < 0 || static_cast<std::size_t>(finalTrackIndex) >= tracks.size())
		{
			return false;
		}

		// Track must be of the same type
		auto startTrackType = static_cast<Track::Type>(clipElement.attributeNode("trackType").value().toInt());
		Track * endTrack = tracks.at( finalTrackIndex );
		if( startTrackType != endTrack->type() )
		{
			return false;
		}
	}

	return true;
}


bool TrackContentWidget::pasteSelection( TimePos clipPos, QDropEvent * de )
{
	const QMimeData * mimeData = de->mimeData();

	if( canPasteSelection( clipPos, de ) == false )
	{
		return false;
	}

	// We set skipSafetyCheck to true because we already called canPasteSelection
	return pasteSelection( clipPos, mimeData, true );
}


bool TrackContentWidget::pasteSelection(TimePos clipPos, const QMimeData* md, bool skipSafetyCheck, bool asInstances,
	TimePos* pastedOffset)
{
	// For decodeKey() and decodeValue()
	using namespace Clipboard;

	// When canPasteSelection was already called before, skipSafetyCheck will skip this
	if( !skipSafetyCheck && canPasteSelection( clipPos, md ) == false )
	{
		return false;
	}

	QString type = decodeKey( md );
	QString value = decodeValue( md );

	// value contains XML needed to reconstruct Clips and place them
	DataFile dataFile( value.toUtf8() );

	// Extract the clip data
	QDomElement clipParent = dataFile.content().firstChildElement("clips");
	QDomNodeList clipNodes = clipParent.childNodes();

	// Extract the track index that was originally clicked
	QDomElement metadata = dataFile.content().firstChildElement( "copyMetadata" );
	QDomAttr tiAttr = metadata.attributeNode( "initialTrackIndex" );
	int initialTrackIndex = tiAttr.value().toInt();
	QDomAttr clipPosAttr = metadata.attributeNode( "grabbedClipPos" );
	TimePos grabbedClipPos = clipPosAttr.value().toInt();

	// Snap the mouse position to the beginning of the dropped bar, in ticks
	const TrackContainer::TrackList& tracks = getTrack()->trackContainer()->tracks();
	const auto currentTrackIt = std::find(tracks.begin(), tracks.end(), getTrack());
	const int currentTrackIndex = currentTrackIt != tracks.end() ? std::distance(tracks.begin(), currentTrackIt) : -1;

	asInstances = asInstances || metadata.attribute("asInstances").toInt();

	// Undo the whole paste at once, including that the source clips became instances
	JournalGroup journalGroup(Engine::projectJournal());
	std::set<Track*> targetTracks;
	for (int i = 0; i < clipNodes.length(); ++i)
	{
		const int trackIndex = clipNodes.item(i).toElement().attribute("trackIndex").toInt();
		targetTracks.insert(tracks.at(trackIndex + currentTrackIndex - initialTrackIndex));
	}
	for (int i = 0; asInstances && i < clipNodes.length(); ++i)
	{
		auto source = MidiClip::findInstanceSource(clipNodes.item(i).toElement());
		if (source && !source->isInstance() && !targetTracks.contains(source->getTrack()))
		{
			source->addJournalCheckPoint();
		}
	}
	for (Track* track : targetTracks) { track->addJournalCheckPoint(); }

	bool wasSelection = m_trackView->trackContainerView()->rubberBand()->selectedObjects().count();

	// Unselect the old group
		const QVector<selectableObject *> so =
			m_trackView->trackContainerView()->selectedObjects();
		for (const auto& obj : so)
		{
			obj->setSelected(false);
		}


	// TODO -- Need to draw the hovericon either way, or ghost the Clips
	// onto their final position.

	float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();
	// All clips should be offset the same amount as the grabbed clip
	auto offset = TimePos(clipPos - grabbedClipPos);
	// Users expect clips to "fall" backwards, so bias the offset
	offset -= TimePos::ticksPerBar() * snapSize / 2;
	// The offset is quantized (rather than the positions) to preserve fine adjustments
	offset = offset.quantize(snapSize);

	// Get the leftmost Clip and fix the offset if it reaches below bar 0
	TimePos leftmostPos = grabbedClipPos;
	for(int i = 0; i < clipNodes.length(); ++i)
	{
		QDomElement outerClipElement = clipNodes.item(i).toElement();
		QDomElement clipElement = outerClipElement.firstChildElement();

		TimePos pos = clipElement.attributeNode("pos").value().toInt();

		if(pos < leftmostPos) { leftmostPos = pos; }
	}
	// Fix offset if it sets the left most Clip to a negative position
	offset = std::max(offset.getTicks(), -leftmostPos.getTicks());
	// If we land on ourselves, offset by one snap
	if (offset == 0 && initialTrackIndex == currentTrackIndex) { offset += TimePos::ticksPerBar() * snapSize; }
	if (pastedOffset) { *pastedOffset = offset; }

	// Restoring sample clips can mean decoding and time-stretching audio, so show progress on slow pastes,
	// both across clips and within a clip that is being stretched
	constexpr int StepsPerClip = 1000;
	QProgressDialog progress(tr("Pasting clips…"), QString(), 0, clipNodes.length() * StepsPerClip, this);
	progress.setWindowModality(Qt::ApplicationModal);
	progress.setMinimumDuration(500);
	int currentClip = 0;
	SampleClip::setLoadProgress([&](float done) {
		progress.setValue(static_cast<int>((currentClip + done) * StepsPerClip));
	});

	for( int i = 0; i<clipNodes.length(); i++ )
	{
		currentClip = i;
		progress.setValue(i * StepsPerClip);
		QDomElement outerClipElement = clipNodes.item( i ).toElement();
		QDomElement clipElement = outerClipElement.firstChildElement();

		int trackIndex = outerClipElement.attributeNode( "trackIndex" ).value().toInt();
		int finalTrackIndex = trackIndex + ( currentTrackIndex - initialTrackIndex );
		Track * t = tracks.at( finalTrackIndex );

		// The new position is the old position plus the offset.
		TimePos pos = clipElement.attributeNode( "pos" ).value().toInt() + offset;

		Clip * clip = t->createClip( pos );
		clip->restoreState( clipElement );
		clip->movePosition(pos); // Because we restored the state, we need to move the Clip again.
		if (auto midiClip = dynamic_cast<MidiClip*>(clip); midiClip && asInstances)
		{
			midiClip->makeInstanceOfCopied(outerClipElement);
		}
		if( wasSelection )
		{
			clip->selectViewOnCreate( true );
		}
	}

	SampleClip::setLoadProgress({});
	progress.reset();

	AutomationClip::resolveAllIDs();

	return true;
}


void TrackContentWidget::dropEvent( QDropEvent * de )
{
	if (handleInlineAutomationDrop(m_trackView, de))
	{
		return;
	}

	const auto pos = position(de);

	TimePos clipPos = TimePos(getPosition(pos.x()));
	if( pasteSelection( clipPos, de ) == true )
	{
		de->accept();
	}
}




void TrackContentWidget::mousePressEvent( QMouseEvent * me )
{
	const auto pos = position(me);

	// Enable box select if control is held when clicking an empty space
	// (If we had clicked a Clip it would have intercepted the mouse event)
	if( me->modifiers() & Qt::ControlModifier ){
		getGUI()->songEditor()->m_editor->setEditMode(SongEditor::EditMode::Select);
	}
	// Forward event to allow box select if the editor supports it and is in that mode
	if( m_trackView->trackContainerView()->allowRubberband() == true )
	{
		QWidget::mousePressEvent( me );
	}
	// Forward shift clicks so tracks can be resized
	else if( me->modifiers() & Qt::ShiftModifier )
	{
		QWidget::mousePressEvent( me );
	}
	// For an unmodified click, create a new Clip
	else if( me->button() == Qt::LeftButton &&
			!m_trackView->trackContainerView()->fixedClips() )
	{
		QVector<selectableObject*> so =  m_trackView->trackContainerView()->rubberBand()->selectedObjects();
		for( int i = 0; i < so.count(); ++i )
		{
			so.at( i )->setSelected( false);
		}
		getTrack()->addJournalCheckPoint();
		const float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();
		const TimePos timePos = TimePos(getPosition(pos.x())).quantize(snapSize, true);
		getTrack()->createClip(timePos);
	}
}




void TrackContentWidget::mouseReleaseEvent( QMouseEvent * me )
{
	getGUI()->songEditor()->syncEditMode();
	QWidget::mouseReleaseEvent(me);
}




void TrackContentWidget::paintEvent( QPaintEvent * pe )
{
	// Assume even-pixels-per-bar. Makes sense, should be like this anyways
	const TrackContainerView * tcv = m_trackView->trackContainerView();
	const int ppb = static_cast<int>( tcv->pixelsPerBar() );
	QPainter p( this );
	// Don't draw background on Pattern Editor
	if (m_trackView->trackContainerView() != getGUI()->patternEditor()->m_editor)
	{
		if (ppb <= 0) { return; }
		const qint64 tileWidth = static_cast<qint64>(ppb) * BARS_PER_GROUP * 2;
		if (tileWidth <= MAX_CACHED_BG_WIDTH)
		{
			if (m_backgroundDirty || m_background.isNull() || m_background.height() != height() || m_background.width() != tileWidth)
			{
				rebuildBackground();
			}
			if (!m_background.isNull())
			{
				const auto rawOffset = static_cast<qint64>(std::llround(
					static_cast<double>(tcv->currentPosition().getTicks()) * ppb / TimePos::ticksPerBar()));
				const int tileW = m_background.width();
				const int offsetX = static_cast<int>(((rawOffset % tileW) + tileW) % tileW);
				p.drawTiledPixmap(rect(), m_background, QPoint(offsetX, 0));
			}
		}
		else
		{
			if (!m_background.isNull()) { m_background = QPixmap(); }
			m_backgroundDirty = false;

			const int h = height();
			const QRect dirty = pe->rect().intersected(rect());
			if (dirty.isEmpty() || h <= 0) { return; }

			const double ticksPerBar = std::max(1, TimePos::ticksPerBar());
			const double originPx = static_cast<double>(tcv->currentPosition().getTicks()) * ppb / ticksPerBar;
			const double leftGlobal = originPx + dirty.left();
			const double rightGlobal = originPx + dirty.right() + 1.0;

			// Alternating 4-bar darker / lighter bands
			const double groupW = static_cast<double>(ppb) * BARS_PER_GROUP;
			const auto firstGroup = static_cast<qint64>(std::floor(leftGlobal / groupW));
			const auto lastGroup = static_cast<qint64>(std::floor((rightGlobal - 1.0) / groupW));
			for (qint64 g = firstGroup; g <= lastGroup; ++g)
			{
				const double gx0 = std::max(leftGlobal, g * groupW) - originPx;
				const double gx1 = std::min(rightGlobal, (g + 1) * groupW) - originPx;
				if (gx1 > gx0)
				{
					p.fillRect(QRectF(gx0, 0.0, gx1 - gx0, h), ((g & 1) == 0) ? darkerColor() : lighterColor());
				}
			}

			const float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();
			const double coarseStep = static_cast<double>(ppb) * ((snapSize >= 1.f) ? snapSize : 1.f);
			double fineRes = snapSize;
			const double pixelsBetweenLines = static_cast<double>(ppb) * snapSize;
			if (pixelsBetweenLines < MIN_PIXELS_BETWEEN_LINES)
			{
				const int scaleFactor = 1 << static_cast<int>(std::ceil(std::log2(MIN_PIXELS_BETWEEN_LINES / pixelsBetweenLines)));
				fineRes *= scaleFactor;
			}
			const double fineStep = static_cast<double>(ppb) * fineRes;

			const auto drawVerticalLines = [&](double step, double xShift) {
				if (step < 1.0) { return; }
				const auto firstIdx = static_cast<qint64>(std::floor((leftGlobal - xShift) / step));
				const auto lastIdx = static_cast<qint64>(std::ceil((rightGlobal - xShift) / step));
				for (qint64 idx = firstIdx; idx <= lastIdx; ++idx)
				{
					const double x = idx * step + xShift - originPx;
					if (x >= dirty.left() - 2.0 && x <= dirty.right() + 2.0)
					{
						p.drawLine(QLineF(x, 0.0, x, h));
					}
				}
			};

			// Fine grid
			p.setPen(QPen(fineGridColor(), fineGridWidth()));
			drawVerticalLines(fineStep, 0.0);

			// Coarse grid
			p.setPen(QPen(coarseGridColor(), coarseGridWidth()));
			drawVerticalLines(coarseStep, 0.0);

			if (embossWidth() > 0)
			{
				p.setPen(QPen(embossColor(), embossWidth()));
				drawVerticalLines(coarseStep, coarseGridWidth() + embossOffset());
			}

			// Horizontal bottom divider
			p.setPen(QPen(horizontalColor(), horizontalWidth()));
			const int hy = h - (horizontalWidth() + 1) / 2;
			p.drawLine(dirty.left(), hy, dirty.right() + 1, hy);
		}
	}
}




void TrackContentWidget::resizeEvent( QResizeEvent * resizeEvent )
{
	// Mark background dirty so it is rebuilt lazily on paintEvent
	m_backgroundDirty = true;
	if (m_inlineAutomationOverlay)
	{
		m_inlineAutomationOverlay->setGeometry(rect());
	}
	if (m_trackView->trackContainerView()->fixedClips())
	{
		// Clips in the pattern editor are as wide as this widget
		for (const auto& clipView : m_clipViews) { clipView->update(); }
	}
	QWidget::resizeEvent( resizeEvent );
}




Track * TrackContentWidget::getTrack()
{
	return m_trackView->getTrack();
}




TimePos TrackContentWidget::endPosition( const TimePos & posStart )
{
	const float ppb = m_trackView->trackContainerView()->pixelsPerBar();
	const int w = width();
	return posStart + static_cast<int>( w * TimePos::ticksPerBar() / ppb );
}

void TrackContentWidget::contextMenuEvent( QContextMenuEvent * cme )
{
	// For hasFormat(), MimeType enum class and getMimeData()
	using namespace Clipboard;

	if( cme->modifiers() )
	{
		return;
	}

	const bool showInlineAuto = SongEditor::abletonStyleAutomationEnabled()
		&& !m_trackView->trackContainerView()->fixedClips()
		&& getTrack()->supportsInlineAutomation();
	const bool hasPasteData = hasFormat(MimeType::StringPair);

	if (!hasPasteData && !showInlineAuto)
	{
		return;
	}

	QMenu contextMenu( this );
	if (hasPasteData)
	{
		QAction *pasteA = contextMenu.addAction( embed::getIcon( "edit_paste" ),
						tr( "Paste" ), [this, cme](){ contextMenuAction( cme, ContextMenuAction::Paste ); } );
		// If we can't paste in the current TCW for some reason, disable the action so the user knows
		pasteA->setEnabled( canPasteSelection( getPosition( cme->x() ), getMimeData() ) ? true : false );

		if (getTrack()->type() == Track::Type::Instrument)
		{
			auto pasteInstance = contextMenu.addAction(embed::getIcon("edit_paste"),
				tr("Paste as instance (%1+Shift+V)").arg(UI_CTRL_KEY),
				[this, cme] { contextMenuAction(cme, ContextMenuAction::PasteAsInstance); });
			pasteInstance->setEnabled(pasteA->isEnabled());
		}
	}

	if (showInlineAuto)
	{
		if (hasPasteData) { contextMenu.addSeparator(); }
		float snapSize = 0.25f;
		if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor)
		{
			snapSize = gui->songEditor()->m_editor->getSnapSize();
		}
		const TimePos insertPos = TimePos(getPosition(cme->x())).quantize(snapSize, true);
		populateInlineAutomationMenu(&contextMenu, m_trackView, insertPos.getTicks());
	}

	contextMenu.exec( QCursor::pos() );
}

void TrackContentWidget::contextMenuAction( QContextMenuEvent * cme, ContextMenuAction action )
{
	// For getMimeData()
	using namespace Clipboard;

	switch( action )
	{
		case ContextMenuAction::Paste:
		case ContextMenuAction::PasteAsInstance:
		// Paste the selection on the TimePos of the context menu event
		TimePos clipPos = getPosition( cme->x() );

		pasteSelection(clipPos, getMimeData(), false, action == ContextMenuAction::PasteAsInstance);
		break;
	}
}


} // namespace lmms::gui
