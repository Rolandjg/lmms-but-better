/*
 * TrackContainerView.cpp - view-component for TrackContainer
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

#include "TrackContainerView.h"


#include <algorithm>

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QFontMetrics>
#include <QLayout>
#include <QMimeData>
#include <QPainter>
#include <QScrollBar>
#include <QWheelEvent>

#include "TrackContainer.h"
#include "AudioEngine.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include "MainWindow.h"
#include "FileBrowser.h"
#include "ImportFilter.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackView.h"
#include "ModernWidgets.h"
#include "PatternTrack.h"
#include "SampleClip.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackLabelButton.h"
#include "TrackView.h"
#include "GuiApplication.h"
#include "PluginFactory.h"

namespace lmms
{

using namespace std;


namespace gui
{

class TrackContainerView::DropIndicatorOverlay : public QWidget
{
public:
	explicit DropIndicatorOverlay(TrackContainerView* owner, QWidget* parent)
		: QWidget(parent)
		, m_owner(owner)
	{
		setAttribute(Qt::WA_TransparentForMouseEvents);
		setAttribute(Qt::WA_NoSystemBackground);
		hide();
	}

	void setTarget(const DropTarget& target)
	{
		m_target = target;
		if (target.mode == DropTarget::Mode::None)
		{
			hide();
			return;
		}
		if (parentWidget())
		{
			setGeometry(parentWidget()->rect());
		}
		show();
		raise();
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		if (m_target.mode == DropTarget::Mode::None || !parentWidget()) { return; }

		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);

		const int trackHeadWidth = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1
			? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
			: DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH;

		QFont badgeFont = font();
		badgeFont.setPixelSize(10);
		p.setFont(badgeFont);
		const QFontMetrics fm(badgeFont);

		const QColor accent = modern::accentColor();
		const QColor surface = modern::sectionColor();
		const QColor textColor = modern::textColor();
		const auto drawBadge = [&](const QString& label, int centerY)
		{
			const int padX = 7;
			const int padY = 2;
			const int pillW = fm.horizontalAdvance(label) + padX * 2;
			const int pillH = fm.height() + padY * 2;
			const int pillX = std::clamp(trackHeadWidth + 8, 8, std::max(8, width() - pillW - 6));
			const int pillY = std::clamp(centerY - pillH / 2, 3, std::max(3, height() - pillH - 3));
			const QRectF pillRect(pillX + 0.5, pillY + 0.5, pillW - 1.0, pillH - 1.0);

			QColor bg = surface;
			bg.setAlpha(232);
			QColor border = accent;
			border.setAlpha(115);

			p.setPen(QPen(border, 1.0));
			p.setBrush(bg);
			p.drawRoundedRect(pillRect, 3.0, 3.0);

			p.setPen(textColor);
			p.drawText(pillRect, Qt::AlignCenter, label);
		};

		if (m_target.mode == DropTarget::Mode::Insert)
		{
			int lineY = 1;
			const auto& views = m_owner->m_trackViews;
			if (!views.isEmpty())
			{
				if (m_target.insertIndex <= 0)
				{
					lineY = views.first()->mapTo(parentWidget(), QPoint(0, 0)).y();
				}
				else if (m_target.insertIndex >= views.size())
				{
					TrackView* last = views.last();
					lineY = last->mapTo(parentWidget(), QPoint(0, last->height())).y();
				}
				else
				{
					lineY = views[m_target.insertIndex]->mapTo(parentWidget(), QPoint(0, 0)).y();
				}
			}
			lineY = std::clamp(lineY, 1, std::max(1, height() - 2));

			QColor lineColor = accent;
			lineColor.setAlpha(210);
			p.fillRect(QRect(0, lineY - 1, width(), 2), lineColor);

			p.setPen(Qt::NoPen);
			p.setBrush(lineColor);
			p.drawEllipse(QPointF(4.0, static_cast<qreal>(lineY)), 2.5, 2.5);

			drawBadge(TrackContainerView::tr("Insert track"), lineY);
		}
		else if (m_target.mode == DropTarget::Mode::Replace && m_target.replaceTrackView)
		{
			TrackView* tv = m_target.replaceTrackView;
			const QRect r(tv->mapTo(parentWidget(), QPoint(0, 0)), tv->size());

			QColor fill = accent;
			fill.setAlpha(20);
			p.fillRect(r, fill);

			QColor leftBar = accent;
			leftBar.setAlpha(190);
			p.fillRect(QRect(r.left(), r.top(), 2, r.height()), leftBar);

			QColor border = accent;
			border.setAlpha(120);
			p.setPen(QPen(border, 1.0));
			p.setBrush(Qt::NoBrush);
			p.drawRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5));

			const QString rawName = tv->getTrack() ? tv->getTrack()->displayName() : QString();
			const QString shortName = fm.elidedText(rawName, Qt::ElideRight, 140);
			const QString label = shortName.isEmpty()
				? TrackContainerView::tr("Replace")
				: TrackContainerView::tr("Replace %1").arg(shortName);

			const int headerCenterY = r.top() + std::min(r.height(), 32) / 2;
			drawBadge(label, headerCenterY);
		}
	}

private:
	TrackContainerView* m_owner;
	DropTarget m_target;
};

TrackContainerView::TrackContainerView( TrackContainer * _tc ) :
	QWidget(),
	ModelView( nullptr, this ),
	JournallingObject(),
	SerializingObjectHook(),
	m_currentPosition( 0, 0 ),
	m_tc( _tc ),
	m_trackViews(),
	m_scrollArea( new scrollArea( this ) ),
	m_ppb( DEFAULT_PIXELS_PER_BAR ),
	m_rubberBand( new RubberBand( m_scrollArea ) )
{
	m_tc->setHook( this );
	//keeps the direction of the widget, undepended on the locale
	setLayoutDirection( Qt::LeftToRight );

	// The main layout - by default it only contains the scroll area,
	// but SongEditor uses the layout to add a TimeLineWidget on top
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing( 0 );
	layout->addWidget( m_scrollArea );

	// The widget that will contain all TrackViews
	auto scrollContent = new QWidget;
	m_scrollLayout = new QVBoxLayout( scrollContent );
	m_scrollLayout->setContentsMargins(0, 0, 0, 0);
	m_scrollLayout->setSpacing( 0 );
	m_scrollLayout->setSizeConstraint( QLayout::SetMinAndMaxSize );

	m_scrollArea->setWidget( scrollContent );
	m_scrollArea->setWidgetResizable(true);

	m_scrollArea->show();
	m_rubberBand->hide();
	m_rubberBand->setEnabled( false );
	m_dropIndicator = new DropIndicatorOverlay(this, m_scrollArea->viewport());

	setAcceptDrops( true );

	connect( Engine::getSong(), SIGNAL(timeSignatureChanged(int,int)),
						this, SLOT(realignTracks()));
	connect( m_tc, SIGNAL(trackAdded(lmms::Track*)),
			this, SLOT(createTrackView(lmms::Track*)),
			Qt::QueuedConnection );
}




TrackContainerView::~TrackContainerView()
{
	while( !m_trackViews.empty() )
	{
		delete m_trackViews.takeLast();
	}
}





void TrackContainerView::saveSettings( QDomDocument & _doc,
							QDomElement & _this )
{
	MainWindow::saveWidgetState( this, _this );
}




void TrackContainerView::loadSettings( const QDomElement & _this )
{
	MainWindow::restoreWidgetState( this, _this );
}




TrackView * TrackContainerView::addTrackView( TrackView * _tv )
{
	m_trackViews.push_back( _tv );
	m_scrollLayout->addWidget( _tv );
	connect(this, &TrackContainerView::positionChanged,
		_tv->getTrackContentWidget(), &TrackContentWidget::changePosition);
	realignTracks();
	return( _tv );
}




void TrackContainerView::removeTrackView( TrackView * _tv )
{
	if (m_dropTarget.replaceTrackView == _tv)
	{
		clearDropIndicator();
	}
	int index = m_trackViews.indexOf( _tv );
	if( index != -1 )
	{
		m_trackViews.removeAt( index );

		disconnect(_tv->getTrackContentWidget());
		m_scrollLayout->removeWidget( _tv );

		realignTracks();
		if( Engine::getSong() )
		{
			Engine::getSong()->setModified();
		}
	}
}




void TrackContainerView::moveTrackView( TrackView * trackView, int indexTo )
{
	// Can't move out of bounds
	if ( indexTo >= m_trackViews.size() || indexTo < 0 ) { return; }

	// Does not need to move to itself
	int indexFrom = m_trackViews.indexOf( trackView );
	if ( indexFrom == indexTo ) { return; }

	PatternTrack::swapPatternTracks( trackView->getTrack(),
			m_trackViews[indexTo]->getTrack() );

	m_tc->moveTrack(trackView->getTrack(), indexTo);

	m_scrollLayout->removeWidget( trackView );
	m_scrollLayout->insertWidget( indexTo, trackView );

	m_trackViews.move( indexFrom, indexTo );

	realignTracks();
}




void TrackContainerView::moveTrackViewUp( TrackView * trackView )
{
	int index = m_trackViews.indexOf( trackView );

	moveTrackView( trackView, index - 1 );
}




void TrackContainerView::moveTrackViewDown( TrackView * trackView )
{
	int index = m_trackViews.indexOf( trackView );

	moveTrackView( trackView, index + 1 );
}

void TrackContainerView::scrollToTrackView( TrackView * _tv )
{
	if (!m_trackViews.contains(_tv))
	{
		qWarning("TrackContainerView::scrollToTrackView: TrackView is not owned by this");
	}
	else
	{
		int currentScrollTop = m_scrollArea->verticalScrollBar()->value();
		int scrollAreaHeight = m_scrollArea->size().height();
		int trackViewTop = _tv->pos().y();
		int trackViewBottom = trackViewTop + _tv->size().height();

		// displayed_location = widget_location - currentScrollTop
		// want to make sure that the widget top has displayed location > 0,
		// and widget bottom < scrollAreaHeight
		// trackViewTop - scrollY > 0 && trackViewBottom - scrollY < scrollAreaHeight
		// therefore scrollY < trackViewTop && scrollY > trackViewBottom - scrollAreaHeight
		int newScroll = std::max( trackViewBottom-scrollAreaHeight, std::min(currentScrollTop, trackViewTop) );
		m_scrollArea->verticalScrollBar()->setValue(newScroll);
	}
}




void TrackContainerView::realignTracks()
{
	for (const auto& trackView : m_trackViews)
	{
		trackView->show();
		trackView->update();
	}

	emit tracksRealigned();
}




TrackView * TrackContainerView::createTrackView( Track * _t )
{
	//m_tc->addJournalCheckPoint();

	// trackAdded() reaches us queued, so the track may have been deleted (e.g. by
	// loading another project) before this runs. Only compare the pointer until
	// it is known to still belong to the container.
	const auto& tracks = m_tc->tracks();
	if (std::find(tracks.begin(), tracks.end(), _t) == tracks.end()) { return nullptr; }

	// Avoid duplicating track views
	for (const auto& trackView : m_trackViews)
	{
		if (trackView->getTrack() == _t) { return trackView; }
	}

	return _t->createView( this );
}




void TrackContainerView::deleteTrackView( TrackView * _tv )
{
	//m_tc->addJournalCheckPoint();

	if (!_tv || !m_trackViews.contains(_tv)) { return; }

	Track * t = _tv->getTrack();
	removeTrackView( _tv );
	delete _tv;

	Engine::audioEngine()->requestChangeInModel();
	delete t;
	Engine::audioEngine()->doneChangeInModel();
}




const TrackView * TrackContainerView::trackViewAt( const int _y ) const
{
	const int abs_y = _y + m_scrollArea->verticalScrollBar()->value();
	int y_cnt = 0;

//	debug code
//	qDebug( "abs_y %d", abs_y );

	for (const auto& trackView : m_trackViews)
	{
		const int y_cnt1 = y_cnt;
		y_cnt += trackView->height();
		if (abs_y >= y_cnt1 && abs_y < y_cnt) { return trackView; }
	}
	return( nullptr );
}




bool TrackContainerView::allowRubberband() const
{
	return( false );
}




bool TrackContainerView::knifeMode() const
{
	return false;
}




void TrackContainerView::setPixelsPerBar( int ppb )
{
	m_ppb = ppb;

	// tell all TrackContentWidgets to update their background tile pixmap
	for (const auto& trackView : m_trackViews)
	{
		trackView->getTrackContentWidget()->updateBackground();
	}
}




void TrackContainerView::clearAllTracks()
{
	clearDropIndicator();
	while( !m_trackViews.empty() )
	{
		TrackView * tv = m_trackViews.takeLast();
		Track * t = tv->getTrack();
		delete tv;
		delete t;
	}
}




QString TrackContainerView::acceptedDragKeys()
{
	return QStringLiteral("presetfile,pluginpresetfile,samplefile,sampleclip_data,instrument,"
		"importedproject,soundfontfile,patchfile,vstpluginfile,projectfile,"
		"track_%1,track_%2")
		.arg(static_cast<int>(Track::Type::Instrument))
		.arg(static_cast<int>(Track::Type::Sample));
}




bool TrackContainerView::isDropIndicatorVisible() const
{
	return m_dropIndicator && !m_dropIndicator->isHidden();
}




TrackContainerView::DropTarget TrackContainerView::resolveDropTarget(
	const QMimeData* mimeData, const QPoint& viewportPos) const
{
	DropTarget result;
	if (!mimeData || !mimeData->hasFormat(Clipboard::mimeType(Clipboard::MimeType::StringPair)))
	{
		return result;
	}

	const QString type = Clipboard::decodeKey(mimeData);
	const bool isInstrumentDrop = (type == QLatin1String("instrument")
		|| type == QLatin1String("presetfile")
		|| type == QLatin1String("pluginpresetfile")
		|| type == QLatin1String("samplefile")
		|| type == QLatin1String("sampleclip_data")
		|| type == QLatin1String("soundfontfile")
		|| type == QLatin1String("patchfile")
		|| type == QLatin1String("vstpluginfile"));

	bool isTrackXmlDrop = false;
	int trackXmlType = -1;
	if (type.startsWith(QLatin1String("track_")))
	{
		bool ok = false;
		const int parsed = QStringView{type}.mid(6).toInt(&ok);
		if (ok)
		{
			isTrackXmlDrop = true;
			trackXmlType = parsed;
		}
	}

	// Global project/import drops don't target a specific track slot.
	if (!isInstrumentDrop && !isTrackXmlDrop)
	{
		return result;
	}

	if (m_trackViews.isEmpty())
	{
		result.mode = DropTarget::Mode::Insert;
		result.insertIndex = 0;
		return result;
	}

	QWidget* viewport = m_scrollArea->viewport();
	for (int i = 0; i < m_trackViews.size(); ++i)
	{
		TrackView* tv = m_trackViews[i];
		const QRect r(tv->mapTo(viewport, QPoint(0, 0)), tv->size());
		if (viewportPos.y() < r.top())
		{
			result.mode = DropTarget::Mode::Insert;
			result.insertIndex = i;
			return result;
		}
		if (viewportPos.y() < r.top() + r.height())
		{
			const int localY = viewportPos.y() - r.top();
			const int h = r.height();
			const bool canReplace = isInstrumentDrop
				? (dynamic_cast<InstrumentTrackView*>(tv) != nullptr)
				: (isTrackXmlDrop && tv->getTrack() && static_cast<int>(tv->getTrack()->type()) == trackXmlType);

			if (canReplace)
			{
				const int edgeZone = std::clamp(h / 4, 6, 12);
				if (localY < edgeZone)
				{
					result.mode = DropTarget::Mode::Insert;
					result.insertIndex = i;
				}
				else if (localY >= h - edgeZone)
				{
					result.mode = DropTarget::Mode::Insert;
					result.insertIndex = i + 1;
				}
				else
				{
					result.mode = DropTarget::Mode::Replace;
					result.replaceTrackView = tv;
				}
			}
			else
			{
				result.mode = DropTarget::Mode::Insert;
				result.insertIndex = (localY < h / 2) ? i : i + 1;
			}
			return result;
		}
	}

	result.mode = DropTarget::Mode::Insert;
	result.insertIndex = m_trackViews.size();
	return result;
}




void TrackContainerView::applyDropAction(QDragMoveEvent* event, const DropTarget& target)
{
	if (target.mode == DropTarget::Mode::Replace && (event->possibleActions() & Qt::MoveAction))
	{
		event->setDropAction(Qt::MoveAction);
		event->accept();
	}
	else
	{
		event->acceptProposedAction();
	}
}




void TrackContainerView::updateDropIndicator(const DropTarget& target)
{
	m_dropTarget = target;
	if (m_dropIndicator)
	{
		m_dropIndicator->setTarget(target);
	}
}




void TrackContainerView::clearDropIndicator()
{
	m_dropTarget = DropTarget{};
	if (m_dropIndicator)
	{
		m_dropIndicator->setTarget(m_dropTarget);
	}
}




void TrackContainerView::placeNewTrackAt(Track* track, int insertIndex)
{
	if (!track) { return; }
	TrackView* tv = createTrackView(track);
	if (tv && insertIndex >= 0 && insertIndex < m_trackViews.size())
	{
		moveTrackView(tv, insertIndex);
	}
}




void TrackContainerView::dragEnterEvent( QDragEnterEvent * _dee )
{
	if (!StringPairDrag::processDragEnterEvent(_dee, acceptedDragKeys()))
	{
		clearDropIndicator();
		return;
	}

	// DropToolBar forwards dragEntered() via signal with toolbar-local coordinates.
	if (sender() != nullptr)
	{
		clearDropIndicator();
		return;
	}

	const QPoint viewportPos = m_scrollArea->viewport()->mapFrom(this, position(_dee));
	const DropTarget target = resolveDropTarget(_dee->mimeData(), viewportPos);
	updateDropIndicator(target);
	applyDropAction(_dee, target);
}




void TrackContainerView::dragMoveEvent(QDragMoveEvent* _dme)
{
	const QPoint viewportPos = m_scrollArea->viewport()->mapFrom(this, position(_dme));
	const DropTarget target = resolveDropTarget(_dme->mimeData(), viewportPos);
	updateDropIndicator(target);
	applyDropAction(_dme, target);
}




void TrackContainerView::dragLeaveEvent(QDragLeaveEvent* _dle)
{
	clearDropIndicator();
	QWidget::dragLeaveEvent(_dle);
}




void TrackContainerView::stopRubberBand()
{
	m_rubberBand->hide();
	m_rubberBand->setEnabled( false );
}




void TrackContainerView::dropEvent( QDropEvent * _de )
{
	const bool fromSignal = (sender() != nullptr);
	const QPoint dropPos = position(_de);
	DropTarget target;
	if (!fromSignal)
	{
		const QPoint viewportPos = m_scrollArea->viewport()->mapFrom(this, dropPos);
		target = resolveDropTarget(_de->mimeData(), viewportPos);
	}
	clearDropIndicator();

	if (target.mode == DropTarget::Mode::Replace && target.replaceTrackView)
	{
		bool droppedOnLabel = false;
		if (auto* itv = dynamic_cast<InstrumentTrackView*>(target.replaceTrackView.data()))
		{
			if (auto* tlb = itv->trackLabelButton())
			{
				droppedOnLabel = tlb->rect().contains(tlb->mapFrom(this, dropPos));
			}
		}
		if (target.replaceTrackView->handleTrackReplaceDrop(_de, droppedOnLabel))
		{
			return;
		}
	}

	const int insertIndex = (target.mode == DropTarget::Mode::Insert) ? target.insertIndex : -1;
	QString type = StringPairDrag::decodeKey( _de );
	QString value = StringPairDrag::decodeValue( _de );
	if( type == "instrument" )
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		// load on the GUI thread: a track without its instrument crashes when
		// its window is opened, and plugins like VST3 must be created here
		it->loadInstrument(value, nullptr, true /* DnD */);
		placeNewTrackAt(it, insertIndex);
		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "samplefile" || type == "pluginpresetfile"
		|| type == "soundfontfile" || type == "vstpluginfile"
		|| type == "patchfile" )
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		PluginFactory::PluginInfoAndKey piakn =
			getPluginFactory()->pluginSupportingExtension(FileItem::extension(value));
		Instrument * i = it->loadInstrument(piakn.info.name(), &piakn.key);
		if (i) { i->loadFile( value ); }
		placeNewTrackAt(it, insertIndex);
		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if (type == "sampleclip_data")
	{
		QString name;
		if (auto buffer = SampleClip::decodeSampleDragData(value, &name); buffer && !buffer->empty())
		{
			auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
			if (it)
			{
				if (Instrument* i = it->loadInstrument(QStringLiteral("audiofileprocessor")))
				{
					i->loadSampleBuffer(std::move(buffer), name);
				}
				placeNewTrackAt(it, insertIndex);
			}
			_de->accept();
		}
	}
	else if( type == "presetfile" )
	{
		DataFile dataFile( value );
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		it->loadPreset(dataFile.content().toElement());
		placeNewTrackAt(it, insertIndex);

		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "importedproject" )
	{
		ImportFilter::import( value, m_tc );
		_de->accept();
	}

	else if( type == "projectfile")
	{
		if( getGUI()->mainWindow()->mayChangeProject(true) )
		{
			Engine::getSong()->loadProject( value );
		}
		_de->accept();
	}

	else if( type.left( 6 ) == "track_" )
	{
		DataFile dataFile( value.toUtf8() );
		Track* track = Track::create( dataFile.content().firstChild().toElement(), m_tc );
		placeNewTrackAt(track, insertIndex);
		_de->accept();
	}
}




RubberBand *TrackContainerView::rubberBand() const
{
	return m_rubberBand;
}




TrackContainerView::scrollArea::scrollArea( TrackContainerView * _parent ) :
	QScrollArea( _parent ),
	m_trackContainerView( _parent )
{
	setFrameStyle( QFrame::NoFrame );
	setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
}




void TrackContainerView::scrollArea::wheelEvent( QWheelEvent * _we )
{
	// always pass wheel-event to parent-widget (song-editor
	// pattern-editor etc.) because they might want to use it for zooming
	// or scrolling left/right if a modifier-key is pressed, otherwise
	// they do not accept it and we pass it up to QScrollArea
	m_trackContainerView->wheelEvent( _we );
	if( !_we->isAccepted() )
	{
		QScrollArea::wheelEvent( _we );
	}
}




unsigned int TrackContainerView::totalHeightOfTracks() const
{
	unsigned int heightSum = 0;
	for (auto & trackView : m_trackViews)
	{
		heightSum += trackView->getTrack()->getHeight();
	}
	return heightSum;
}

} // namespace gui


} // namespace lmms
