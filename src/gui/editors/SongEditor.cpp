/*
 * SongEditor.cpp - basic window for song-editing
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

#include "SongEditor.h"

#include <cmath>

#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QDomElement>
#include <QMimeData>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMdiArea>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QTextEdit>
#include <QTimeLine>

#include "ActionGroup.h"
#include "AudioDevice.h"
#include "AudioEngine.h"
#include "AudioRecorder.h"
#include "AutomatableSlider.h"
#include "Clip.h"
#include "Clipboard.h"
#include "ClipView.h"
#include "ComboBox.h"
#include "ConfigManager.h"
#include "CPULoadWidget.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include <QPainter>
#include <QPainterPath>
#include "embed.h"
#include "GuiApplication.h"
#include "KeyboardShortcuts.h"
#include "Knob.h"
#include "LcdSpinBox.h"
#include "MainWindow.h"
#include "MeterDialog.h"
#include "Oscilloscope.h"
#include "PianoRoll.h"
#include "PositionLine.h"
#include "SubWindow.h"
#include "TextFloat.h"
#include "TimeDisplayWidget.h"
#include "TimeLineWidget.h"
#include "TrackContentWidget.h"
#include "TrackView.h"

namespace lmms::gui
{

namespace
{

//! A little flag, drawn so it follows the theme's icon size
QIcon markerIcon()
{
	QPixmap pixmap(32, 32);
	pixmap.fill(Qt::transparent);
	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(QPen(QColor(220, 226, 234), 2.5, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(QPointF(9, 5), QPointF(9, 28));
	QPainterPath flag;
	flag.moveTo(10, 6);
	flag.lineTo(26, 6);
	flag.lineTo(21, 11.5);
	flag.lineTo(26, 17);
	flag.lineTo(10, 17);
	flag.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(29, 226, 118));
	p.drawPath(flag);
	return pixmap;
}

//! Ableton-style automation mode icon: two breakpoints linked by a crisp envelope line
QIcon automationModeIcon()
{
	QPixmap pixmap(32, 32);
	pixmap.fill(Qt::transparent);
	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(QPen(QColor(255, 107, 87), 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawLine(QPointF(5, 22), QPointF(11, 22));
	p.drawLine(QPointF(11, 22), QPointF(21, 10));
	p.drawLine(QPointF(21, 10), QPointF(27, 10));
	p.setPen(QPen(QColor(24, 28, 34), 1.4));
	p.setBrush(QColor(255, 132, 115));
	p.drawEllipse(QPointF(11, 22), 3.6, 3.6);
	p.drawEllipse(QPointF(21, 10), 3.6, 3.6);
	return pixmap;
}

//! Pencil icon for Ableton-style automation draw mode (B)
QIcon automationDrawIcon()
{
	QPixmap pixmap(32, 32);
	pixmap.fill(Qt::transparent);
	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing);
	// Subtle stepped wave at bottom
	p.setPen(QPen(QColor(255, 107, 87, 190), 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	QPainterPath wave;
	wave.moveTo(4, 26);
	wave.lineTo(10, 26);
	wave.lineTo(10, 21);
	wave.lineTo(16, 21);
	wave.lineTo(16, 26);
	wave.lineTo(27, 26);
	p.drawPath(wave);
	// Angled pencil body
	p.save();
	p.translate(18, 12);
	p.rotate(-45);
	p.setPen(QPen(QColor(24, 28, 34), 1.3));
	p.setBrush(QColor(255, 154, 118));
	p.drawRoundedRect(QRectF(-7, -3.2, 15, 6.4), 1.5, 1.5);
	// Pencil tip
	QPainterPath tip;
	tip.moveTo(-7, -3.2);
	tip.lineTo(-12, 0);
	tip.lineTo(-7, 3.2);
	tip.closeSubpath();
	p.setBrush(QColor(238, 226, 200));
	p.drawPath(tip);
	p.restore();
	return pixmap;
}

} // namespace

namespace
{

constexpr int MIN_PIXELS_PER_BAR = 4;
constexpr int MAX_PIXELS_PER_BAR = 32768;
//! Keeps the legacy [0..200] slider positions aligned with [4..400] px/bar while extending smoothly up to MAX_PIXELS_PER_BAR
constexpr int ZOOM_STEPS = 390;
//! As far as a notch of the mouse wheel zooms
constexpr int ZOOM_KEY_STEP = 10;

constexpr std::array SNAP_SIZES{8.f, 4.f, 2.f, 1.f, 1/2.f, 1/4.f, 1/8.f, 1/16.f};
constexpr std::array PROPORTIONAL_SNAP_SIZES{64.f, 32.f, 16.f, 8.f, 4.f, 2.f, 1.f, 1/2.f, 1/4.f, 1/8.f, 1/16.f, 1/32.f, 1/64.f, 1/192.f};

}



SongEditor::SongEditor( Song * song ) :
	TrackContainerView( song ),
	m_song( song ),
	m_zoomingModel(new IntModel(calculateZoomSliderValue(DEFAULT_PIXELS_PER_BAR), 0, ZOOM_STEPS, nullptr, tr("Zoom"))),
	m_snappingModel(new ComboBoxModel()),
	m_proportionalSnap( false ),
	m_scrollBack( false ),
	m_smoothScroll( ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt() ),
	m_mode(EditMode::Draw),
	m_origin(),
	m_scrollPos(),
	m_mousePos(),
	m_rubberBandStartTrackview(0),
	m_rubberbandStartTimePos(0),
	m_rubberbandPixelsPerBar(DEFAULT_PIXELS_PER_BAR),
	m_trackHeadWidth(ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt()==1
					 ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
					 : DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH),
	m_selectRegion(false)
{
	// Set up timeline
	m_timeLine = new TimeLineWidget(m_trackHeadWidth, 32, pixelsPerBar(),
		m_song->getTimeline(Song::PlayMode::Song),
		m_currentPosition, this
	);
	m_timeLine->setObjectName("songEditorTimeLine");
	m_timeLine->setMarkersEnabled(true);
	connect(this, &TrackContainerView::positionChanged, m_timeLine, qOverload<>(&QWidget::update));
	connect(m_timeLine->timeline(), &Timeline::positionChanged, this, &SongEditor::updatePosition);
	connect( m_timeLine, SIGNAL(regionSelectedFromPixels(int,int)),
			this, SLOT(selectRegionFromPixels(int,int)));
	connect( m_timeLine, SIGNAL(selectionFinished()),
			 this, SLOT(stopRubberBand()));

	// when tracks realign, adjust height of position line
	connect(this, &TrackContainerView::tracksRealigned, this, &SongEditor::updatePositionLine);

	m_positionLine = new PositionLine(this, Song::PlayMode::Song);
	static_cast<QVBoxLayout *>( layout() )->insertWidget( 1, m_timeLine );

	connect( m_song, SIGNAL(playbackStateChanged()),
			 m_positionLine, SLOT(update()));

	// When zoom changes, update position line
	// But we must convert pixels per bar to a zoom factor where 1.0 is 100%
	connect(this, &SongEditor::pixelsPerBarChanged, m_positionLine,
		[this]() {
			m_positionLine->zoomChange(pixelsPerBar() / float(DEFAULT_PIXELS_PER_BAR));
			updatePositionLine();
		});

	// Ensure loop markers snap to same increments as clips. Zoom & proportional
	// snap changes are handled in zoomingChanged() and toggleProportionalSnap()
	connect(m_snappingModel, &ComboBoxModel::dataChanged,
		[this]() { m_timeLine->setSnapSize(getSnapSize()); });

	connect(ConfigManager::inst(), &ConfigManager::valueChanged, this,
		[this](const QString& cls, const QString& attr, const QString& val) {
			if (cls == QLatin1String("ui") && attr == QLatin1String("abletonstyleautomation"))
			{
				const bool enabled = val.toInt() != 0;
				setAutomationMode(enabled);
				emit abletonStyleAutomationSettingChanged(enabled);
			}
		});


	// add some essential widgets to global tool-bar
	QWidget * tb = getGUI()->mainWindow()->toolBar();

	getGUI()->mainWindow()->addSpacingToToolBar( 24 );

	// The song's readouts and master controls sit on recessed "decks", like the display
	// panel of a hardware groovebox
	const auto makeDeck = [tb]() {
		auto holder = new QWidget(tb);
		auto holderLayout = new QVBoxLayout(holder);
		holderLayout->setContentsMargins(0, 4, 0, 4);
		auto deck = new QWidget(holder);
		deck->setObjectName("toolbarDeck");
		deck->setAttribute(Qt::WA_StyledBackground);
		holderLayout->addWidget(deck);
		auto layout = new QGridLayout(deck);
		layout->setContentsMargins(8, 2, 8, 1);
		layout->setHorizontalSpacing(8);
		layout->setVerticalSpacing(1);
		holder->setFixedHeight(72);
		return std::pair{holder, layout};
	};
	auto [transportDeck, transportLayout] = makeDeck();
	auto [masterDeck, masterLayout] = makeDeck();

	m_tempoSpinBox = new LcdSpinBox( 3, tb, tr( "Tempo" ) );
	m_tempoSpinBox->setModel( &m_song->m_tempoModel );
	m_tempoSpinBox->setLabel( tr( "TEMPO" ) );
	m_tempoSpinBox->setToolTip(tr("Tempo in BPM"));

	transportLayout->addWidget(m_tempoSpinBox, 0, 0, Qt::AlignLeft | Qt::AlignBottom);
	transportLayout->addWidget(new TimeDisplayWidget, 1, 0, Qt::AlignLeft | Qt::AlignTop);

	m_timeSigDisplay = new MeterDialog( this, true );
	m_timeSigDisplay->setModel( &m_song->m_timeSigModel );
	transportLayout->addWidget(m_timeSigDisplay, 0, 1, 2, 1, Qt::AlignVCenter);

	auto swingBox = new QWidget(transportDeck);
	auto swingLayout = new QVBoxLayout(swingBox);
	swingLayout->setContentsMargins(0, 0, 0, 0);
	swingLayout->setSpacing(2);

	m_swingKnob = new Knob(KnobType::Bright26, tr("SWING"), swingBox,
		Knob::LabelRendering::LegacyFixedFontSize, tr("Global swing"));
	m_swingKnob->setModel(&m_song->m_swingModel);
	m_swingKnob->setHintText(tr("Global swing:"), "%");
	m_swingKnob->setToolTip(tr("Global swing amount (0% = straight, ~67% = triplet, 100% = dotted)"));

	m_swingGridButton = new QPushButton(swingBox);
	m_swingGridButton->setCheckable(true);
	m_swingGridButton->setFixedSize(44, 16);
	m_swingGridButton->setStyleSheet("QPushButton { padding: 0px 4px; font-size: 10px; }");
	m_swingGridButton->setFocusPolicy(Qt::NoFocus);
	m_swingGridButton->setToolTip(tr("Toggle swing grid between 1/16 and 1/8 notes"));
	auto syncSwingGridButton = [this]() {
		const bool eighth = m_song->m_swingGridEighthModel.value();
		m_swingGridButton->setChecked(eighth);
		m_swingGridButton->setText(eighth ? tr("1/8") : tr("1/16"));
	};
	syncSwingGridButton();
	connect(m_swingGridButton, &QPushButton::clicked, this, [this](bool checked) {
		m_song->m_swingGridEighthModel.setValue(checked);
	});
	connect(&m_song->m_swingGridEighthModel, &BoolModel::dataChanged, this, syncSwingGridButton);

	swingLayout->addWidget(m_swingKnob, 0, Qt::AlignHCenter);
	swingLayout->addWidget(m_swingGridButton, 0, Qt::AlignHCenter);

	transportLayout->addWidget(swingBox, 0, 2, 2, 1, Qt::AlignVCenter);

	getGUI()->mainWindow()->addWidgetToToolBar(transportDeck);

	getGUI()->mainWindow()->addSpacingToToolBar( 8 );

	auto master_vol_lbl = new QLabel(tb);
	master_vol_lbl->setPixmap( embed::getIconPixmap( "master_volume" ) );

	m_masterVolumeSlider = new AutomatableSlider( tb,
							tr( "Master volume" ) );
	m_masterVolumeSlider->setModel( &m_song->m_masterVolumeModel );
	m_masterVolumeSlider->setOrientation( Qt::Vertical );
	m_masterVolumeSlider->setPageStep( 1 );
	m_masterVolumeSlider->setTickPosition( QSlider::TicksLeft );
	m_masterVolumeSlider->setFixedSize( 26, 50 );
	m_masterVolumeSlider->setTickInterval( 50 );
	m_masterVolumeSlider->setToolTip(tr("Master volume"));

	connect( m_masterVolumeSlider, SIGNAL(logicValueChanged(int)), this,
			SLOT(setMasterVolume(int)));
	connect( m_masterVolumeSlider, SIGNAL(sliderPressed()), this,
			SLOT(showMasterVolumeFloat()));
	connect( m_masterVolumeSlider, SIGNAL(logicSliderMoved(int)), this,
			SLOT(updateMasterVolumeFloat(int)));
	connect( m_masterVolumeSlider, SIGNAL(sliderReleased()), this,
			SLOT(hideMasterVolumeFloat()));

	m_mvsStatus = new TextFloat;
	m_mvsStatus->setTitle(tr("Master volume"));
	m_mvsStatus->setPixmap(embed::getIconPixmap("master_volume"));

	masterLayout->addWidget(master_vol_lbl, 0, 0, Qt::AlignVCenter);
	masterLayout->addWidget(m_masterVolumeSlider, 0, 1, Qt::AlignVCenter);

	auto master_pitch_lbl = new QLabel(tb);
	master_pitch_lbl->setPixmap( embed::getIconPixmap( "master_pitch" ) );

	m_masterPitchSlider = new AutomatableSlider( tb, tr( "Global transposition" ) );
	m_masterPitchSlider->setModel( &m_song->m_masterPitchModel );
	m_masterPitchSlider->setOrientation( Qt::Vertical );
	m_masterPitchSlider->setPageStep( 1 );
	m_masterPitchSlider->setTickPosition( QSlider::TicksLeft );
	m_masterPitchSlider->setFixedSize( 26, 50 );
	m_masterPitchSlider->setTickInterval( 12 );
	m_masterPitchSlider->setToolTip(tr("Global transposition"));
	connect( m_masterPitchSlider, SIGNAL(logicValueChanged(int)), this,
			SLOT(setMasterPitch(int)));
	connect( m_masterPitchSlider, SIGNAL(sliderPressed()), this,
			SLOT(showMasterPitchFloat()));
	connect( m_masterPitchSlider, SIGNAL(logicSliderMoved(int)), this,
			SLOT(updateMasterPitchFloat(int)));
	connect( m_masterPitchSlider, SIGNAL(sliderReleased()), this,
			SLOT(hideMasterPitchFloat()));

	m_mpsStatus = new TextFloat;
	m_mpsStatus->setTitle( tr( "Global transposition" ) );
	m_mpsStatus->setPixmap( embed::getIconPixmap( "master_pitch" ) );

	masterLayout->addWidget(master_pitch_lbl, 0, 2, Qt::AlignVCenter);
	masterLayout->addWidget(m_masterPitchSlider, 0, 3, Qt::AlignVCenter);

	// create widget for oscilloscope- and cpu-load-widget
	auto vc_w = new QWidget(masterDeck);
	auto vcw_layout = new QVBoxLayout(vc_w);
	vcw_layout->setContentsMargins(0, 0, 0, 0);
	vcw_layout->setSpacing( 0 );

	vcw_layout->addStretch();
	vcw_layout->addWidget( new Oscilloscope( vc_w ) );

	vcw_layout->addWidget( new CPULoadWidget( vc_w ) );
	vcw_layout->addStretch();

	masterLayout->addWidget(vc_w, 0, 4, Qt::AlignVCenter);
	masterLayout->setColumnMinimumWidth(4, 0);
	masterLayout->setHorizontalSpacing(4);
	getGUI()->mainWindow()->addWidgetToToolBar(masterDeck);

	static_cast<QVBoxLayout *>( layout() )->insertWidget( 0, m_timeLine );

	m_leftRightScroll = new QScrollBar( Qt::Horizontal, this );
	m_leftRightScroll->setMinimum(0);
	m_leftRightScroll->setMaximum(0);
	m_leftRightScroll->setSingleStep(1);
	m_leftRightScroll->setPageStep(20 * TimePos::ticksPerBar());
	static_cast<QVBoxLayout *>( layout() )->addWidget( m_leftRightScroll );
	connect( m_leftRightScroll, SIGNAL(valueChanged(int)),
					this, SLOT(scrolled(int)));
	connect( m_song, SIGNAL(lengthChanged(int)),
			this, SLOT(updateScrollBar(int)));
	connect(m_leftRightScroll, SIGNAL(valueChanged(int)),this, SLOT(updateRubberband()));
	connect(contentWidget()->verticalScrollBar(), SIGNAL(valueChanged(int)),this, SLOT(updateRubberband()));
	connect(m_timeLine, SIGNAL(selectionFinished()), this, SLOT(stopSelectRegion()));


	// Set up zooming model
	m_zoomingModel->setParent(this);
	m_zoomingModel->setJournalling(false);
	connect(m_zoomingModel, SIGNAL(dataChanged()), this, SLOT(zoomingChanged()));
	m_zoomingModel->setInitValue(ConfigManager::inst()->value("ui","songeditorzoom",QString::number(calculateZoomSliderValue(DEFAULT_PIXELS_PER_BAR))).toInt());


	// Set up snapping model
	m_snappingModel->setParent(this);
	for (float bars : SNAP_SIZES)
	{
		if (bars > 1.0f)
		{
			m_snappingModel->addItem(QString("%1 Bars").arg(bars));
		}
		else if (bars == 1.0f)
		{
			m_snappingModel->addItem( "1 Bar" );
		}
		else
		{
			m_snappingModel->addItem(QString("1/%1 Bar").arg(1 / bars));
		}
	}
	m_snappingModel->setInitValue(ConfigManager::inst()->value("ui", "songeditorsnap", QString::number(m_snappingModel->findText( "1/4 Bar" ))).toInt());

	setFocusPolicy( Qt::StrongFocus );
	setFocus();
}

SongEditor::~SongEditor()
{
	ConfigManager::inst()->setValue("ui", "songeditorzoom", QString::number(m_zoomingModel->value()));
	ConfigManager::inst()->setValue("ui", "songeditorsnap", QString::number(m_snappingModel->value()));
}


void SongEditor::saveSettings( QDomDocument& doc, QDomElement& element )
{
	MainWindow::saveWidgetState( parentWidget(), element );
}

void SongEditor::loadSettings( const QDomElement& element )
{
	MainWindow::restoreWidgetState(parentWidget(), element);
}




float SongEditor::getSnapSize() const
{
	float snapSize = SNAP_SIZES[m_snappingModel->value()];

	// If proportional snap is on, we snap to finer values when zoomed in
	if (m_proportionalSnap)
	{
		// Finds the closest available snap size
		const float optimalSize = snapSize * DEFAULT_PIXELS_PER_BAR / pixelsPerBar();
		return *std::min_element(PROPORTIONAL_SNAP_SIZES.begin(), PROPORTIONAL_SNAP_SIZES.end(), [optimalSize](float a, float b)
		{
			return std::abs(a - optimalSize) < std::abs(b - optimalSize);
		});
	}

	return snapSize;
}

QString SongEditor::getSnapSizeString() const
{
	float bars = getSnapSize();

	if (bars < 1)
	{
		return QString(tr("1/%1 Bar")).arg(round(1 / bars));
	}
	else if (bars >= 2)
	{
		return QString(tr("%1 Bars")).arg(bars);
	}
	else
	{
		return QString("1 Bar");
	}
}

void SongEditor::scrolled( int new_pos )
{
	update();
	emit positionChanged(m_currentPosition = TimePos(new_pos));
	updatePositionLine();
}




void SongEditor::selectRegionFromPixels(int xStart, int xEnd)
{
	if (!m_selectRegion)
	{
		m_selectRegion = true;

		//deselect all clips
		for (auto &it : findChildren<selectableObject *>()) { it->setSelected(false); }

		rubberBand()->setEnabled(true);
		rubberBand()->show();

		//we save the position of scrollbars, mouse position and zooming level
		m_origin = QPoint(xStart, 0);
		m_scrollPos = QPoint(m_leftRightScroll->value(), contentWidget()->verticalScrollBar()->value());
		m_rubberbandPixelsPerBar = pixelsPerBar();

		//calculate the song position where the mouse was clicked
		m_rubberbandStartTimePos = TimePos((xStart - m_trackHeadWidth)
											/ pixelsPerBar() * TimePos::ticksPerBar())
											+ m_currentPosition;
		m_rubberBandStartTrackview = 0;
	}
	//the current mouse position within the borders of song editor
	m_mousePos = QPoint(qMax(m_trackHeadWidth, qMin(xEnd, width()))
						, std::numeric_limits<int>::max());
	updateRubberband();
}




void SongEditor::stopSelectRegion()
{
	m_selectRegion = false;
}




void SongEditor::updateRubberband()
{
	if (rubberBandActive())
	{
		int originX = m_origin.x();

		//take care of the zooming
		if (m_rubberbandPixelsPerBar != pixelsPerBar())
		{
			originX = m_trackHeadWidth + (originX - m_trackHeadWidth) * pixelsPerBar() / m_rubberbandPixelsPerBar;
		}

		//take care of the scrollbar position
		const int hs = static_cast<int>(std::llround(
			static_cast<double>(m_leftRightScroll->value() - m_scrollPos.x()) * pixelsPerBar() / TimePos::ticksPerBar()));
		int vs = contentWidget()->verticalScrollBar()->value() - m_scrollPos.y();

		//the adjusted origin point
		QPoint origin = QPoint(qMax(originX - hs, m_trackHeadWidth), m_origin.y() - vs);

		//paint the rubber band rect
		rubberBand()->setGeometry(QRect(origin,
										contentWidget()->mapFromParent(QPoint(m_mousePos.x(), m_mousePos.y()))
										).normalized());

		//the index of the TrackView the mouse is hover
		int rubberBandTrackview = trackIndexFromSelectionPoint(m_mousePos.y());

		//the time position the mouse is hover
		TimePos rubberbandTimePos = TimePos((qMin(m_mousePos.x(), width()) - m_trackHeadWidth)
											  / pixelsPerBar() * TimePos::ticksPerBar())
											  + m_currentPosition;

		//are clips in the rect of selection?
		for (auto &it : findChildren<selectableObject *>())
		{
			auto clip = dynamic_cast<ClipView*>(it);
			if (clip)
			{
				auto indexOfTrackView = trackViews().indexOf(clip->getTrackView());
				bool isBeetweenRubberbandViews = indexOfTrackView >= qMin(m_rubberBandStartTrackview, rubberBandTrackview)
											  && indexOfTrackView <= qMax(m_rubberBandStartTrackview, rubberBandTrackview);
				bool isBeetweenRubberbandTimePos = clip->getClip()->endPosition() >= qMin(m_rubberbandStartTimePos, rubberbandTimePos)
											  && clip->getClip()->startPosition() <= qMax(m_rubberbandStartTimePos, rubberbandTimePos);
				it->setSelected(isBeetweenRubberbandViews && isBeetweenRubberbandTimePos);
			}
		}
	}
}




void SongEditor::setEditMode( EditMode mode )
{
	m_mode = mode;
}

void SongEditor::setEditModeDraw()
{
	setEditMode(EditMode::Draw);
}

void SongEditor::setEditModeKnife()
{
	setEditMode(EditMode::Knife);
}

void SongEditor::setEditModeSelect()
{
	setEditMode(EditMode::Select);
}

void SongEditor::toggleProportionalSnap()
{
	m_proportionalSnap = !m_proportionalSnap;
	m_timeLine->setSnapSize(getSnapSize());

	emit proportionalSnapChanged();
}




void SongEditor::keyPressEvent( QKeyEvent * ke )
{
	bool isShiftPressed = ke->modifiers() & Qt::ShiftModifier;
	if( isShiftPressed &&
						( ke->key() == Qt::Key_Insert || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Return ) )
	{
		m_song->insertBar();
	}
	else if( isShiftPressed &&
						( ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace ) )
	{
		m_song->removeBar();
	}
	else if( ke->key() == Qt::Key_Left )
	{
		tick_t t = m_song->getPlayPos(Song::PlayMode::Song).getTicks() - TimePos::ticksPerBar();
		if( t >= 0 )
		{
			m_song->setPlayPos( t, Song::PlayMode::Song );
			if (!m_song->isPlaying()) { m_song->setPlayPos(t, Song::PlayMode::None); }
		}
	}
	else if( ke->key() == Qt::Key_Right )
	{
		tick_t t = m_song->getPlayPos(Song::PlayMode::Song).getTicks() + TimePos::ticksPerBar();
		if( t < MaxSongLength )
		{
			m_song->setPlayPos( t, Song::PlayMode::Song );
			if (!m_song->isPlaying()) { m_song->setPlayPos(t, Song::PlayMode::None); }
		}
	}
	else if( ke->key() == Qt::Key_Home )
	{
		m_song->setPlayPos( 0, Song::PlayMode::Song );
		if (!m_song->isPlaying()) { m_song->setPlayPos(0, Song::PlayMode::None); }
	}
	else if( ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace )
	{
		QVector<selectableObject *> so = selectedObjects();
		for (const auto& selectedClip : so)
		{
			auto clipv = dynamic_cast<ClipView*>(selectedClip);
			clipv->remove();
		}
	}
	else if( ke->key() == Qt::Key_A && ke->modifiers() & Qt::ControlModifier )
	{
		selectAllClips( !isShiftPressed );
	}
	else if (ke->key() == Qt::Key_C && ke->modifiers() == Qt::ControlModifier)
	{
		copyClips();
	}
	else if (ke->key() == Qt::Key_V
		&& (ke->modifiers() & ~Qt::ShiftModifier & ~Qt::KeypadModifier) == Qt::ControlModifier)
	{
		pasteClips(isShiftPressed);
	}
	else if (ke->key() == Qt::Key_D && ke->modifiers() == Qt::ControlModifier)
	{
		const auto clipViews = activeClipViews();
		if (!clipViews.isEmpty()) { clipViews.first()->duplicate(clipViews); }
	}
	else if( ke->key() == Qt::Key_Escape )
	{
		selectAllClips( false );
	}
	else if (ke->key() == Qt::Key_0 && ke->modifiers() & Qt::ControlModifier)
	{
		m_zoomingModel->reset();
	}
	else
	{
		QWidget::keyPressEvent(ke);
	}
}



QVector<ClipView*> SongEditor::activeClipViews()
{
	QVector<ClipView*> clipViews;
	for (selectableObject* object : selectedObjects())
	{
		if (auto clipView = dynamic_cast<ClipView*>(object)) { clipViews.append(clipView); }
	}
	// Without a selection, use the clip that was clicked last
	if (clipViews.isEmpty())
	{
		if (auto clipView = dynamic_cast<ClipView*>(QApplication::focusWidget()); clipView && isAncestorOf(clipView))
		{
			clipViews.append(clipView);
		}
	}
	std::stable_sort(clipViews.begin(), clipViews.end(), [](ClipView* a, ClipView* b)
	{
		return Clip::comparePosition(a->getClip(), b->getClip());
	});
	return clipViews;
}




void SongEditor::copyClips()
{
	const auto clipViews = activeClipViews();
	// The first clip is the one that gets pasted at the song position
	if (!clipViews.isEmpty()) { clipViews.first()->copy(clipViews); }
}




void SongEditor::pasteClips(bool asInstances)
{
	if (!Clipboard::hasFormat(Clipboard::MimeType::StringPair)) { return; }
	const QMimeData* mimeData = Clipboard::getMimeData();
	if (!Clipboard::decodeKey(mimeData).startsWith("clip_")) { return; }

	DataFile dataFile(Clipboard::decodeValue(mimeData).toUtf8());
	const QDomElement metadata = dataFile.content().firstChildElement("copyMetadata");

	// Paste onto the tracks the clips came from, or the focused track if they are from somewhere else
	TrackView* target = nullptr;
	const auto& tracks = m_song->tracks();
	const auto index = metadata.attribute("initialTrackIndex").toUInt();
	const bool sameContainer = metadata.attribute("trackContainerId").toUInt() == m_song->id() && index < tracks.size();
	for (TrackView* view : trackViews())
	{
		if (sameContainer ? view->getTrack() == tracks[index] : view->isAncestorOf(QApplication::focusWidget()))
		{
			target = view;
			break;
		}
	}
	if (!target) { return; }

	const tick_t sourceStart = metadata.attribute("grabbedClipPos").toInt();
	tick_t sourceEnd = sourceStart;
	const QDomElement clips = dataFile.content().firstChildElement("clips");
	for (auto e = clips.firstChildElement(); !e.isNull(); e = e.nextSiblingElement())
	{
		const QDomElement clip = e.firstChildElement();
		sourceEnd = std::max(sourceEnd, clip.attribute("pos").toInt() + clip.attribute("len").toInt());
	}

	const tick_t snap = std::max<tick_t>(1, static_cast<tick_t>(TimePos::ticksPerBar() * getSnapSize()));
	const tick_t halfSnap = snap / 2;
	// The copies keep their place relative to the grid, so the next free place can be a bit behind the end of a clip
	const auto freePosition = [&](tick_t end) {
		return sourceStart + static_cast<tick_t>(std::ceil(static_cast<double>(end - sourceStart) / snap)) * snap;
	};
	tick_t position = m_song->getPlayPos(Song::PlayMode::Song).getTicks();
	// Put the copy behind the original rather than on top of it
	if (sameContainer && std::abs(position - sourceStart) <= halfSnap) { position = freePosition(sourceEnd); }

	// pasteSelection() expects a mouse position and rounds it down
	auto content = target->getTrackContentWidget();
	const TimePos pastePosition(position + halfSnap);
	if (!content->canPasteSelection(pastePosition, mimeData, true)) { return; }
	TimePos offset;
	if (!content->pasteSelection(pastePosition, mimeData, true, asInstances, &offset)) { return; }

	// Move on, so that pasting repeatedly lines up the copies
	if (const tick_t next = freePosition(sourceEnd + offset); !m_song->isPlaying() && next < MaxSongLength)
	{
		m_song->setPlayPos(next, Song::PlayMode::Song);
		m_song->setPlayPos(next, Song::PlayMode::None);
	}
}




void SongEditor::adjustLeftRightScoll(int value)
{
	if (value == 0) { return; }
	const double deltaTicks = -static_cast<double>(value) * DEFAULT_PIXELS_PER_BAR / pixelsPerBar();
	if ((deltaTicks > 0.0 && m_horizontalScrollRemainder < 0.0)
		|| (deltaTicks < 0.0 && m_horizontalScrollRemainder > 0.0))
	{
		m_horizontalScrollRemainder = 0.0;
	}
	m_horizontalScrollRemainder += deltaTicks;
	int wholeTicks = static_cast<int>(std::trunc(m_horizontalScrollRemainder));
	if (wholeTicks == 0 && std::abs(value) >= WheelAccumulator::DefaultUnitsPerStep)
	{
		// Ensure a full mouse wheel notch always nudges at least 1 tick even at extreme zoom
		wholeTicks = deltaTicks > 0.0 ? 1 : -1;
		m_horizontalScrollRemainder = 0.0;
	}
	else
	{
		m_horizontalScrollRemainder -= wholeTicks;
	}
	if (wholeTicks != 0)
	{
		m_leftRightScroll->setValue(m_leftRightScroll->value() + wholeTicks);
	}
}


void SongEditor::wheelEvent( QWheelEvent * we )
{
	const auto posX = we->position().toPoint().x();
	if ((we->modifiers() & Qt::ControlModifier) && (posX > m_trackHeadWidth))
	{
		we->accept();
		// when Alt is pressed, wheelEvent returns delta for x coordinate (mimics horizontal mouse wheel)
		const int steps = m_wheelSteps.steps(we, we->angleDelta().y() + we->angleDelta().x());
		if (steps == 0) { return; }

		const int x = posX - m_trackHeadWidth;
		// tick based on the mouse x-position where the scroll wheel was used
		const double tick = static_cast<double>(x) / pixelsPerBar() * TimePos::ticksPerBar();

		// move zoom slider (pixelsPerBar will change automatically)
		const int step = (we->modifiers() & Qt::ShiftModifier) ? 2 : ZOOM_KEY_STEP;
		m_zoomingModel->incValue(step * steps);

		// scroll to zooming around cursor's tick
		const double newTick = static_cast<double>(x) / pixelsPerBar() * TimePos::ticksPerBar();
		m_leftRightScroll->setValue(m_leftRightScroll->value() + static_cast<int>(std::lround(tick - newTick)));

		// update timeline
		m_timeLine->setPixelsPerBar(pixelsPerBar());
		// and make sure, all Clip's are resized and relocated
		realignTracks();
	}

	// FIXME: Reconsider if determining orientation is necessary in Qt6.
	else if (std::abs(we->angleDelta().x()) > std::abs(we->angleDelta().y())) // scrolling is horizontal
	{
		adjustLeftRightScoll(we->angleDelta().x());
	}
	else if (we->modifiers() & Qt::ShiftModifier)
	{
		adjustLeftRightScoll(we->angleDelta().y());
	}
	else
	{
		we->ignore();
		return;
	}
	we->accept();
}




void SongEditor::mousePressEvent(QMouseEvent *me)
{
	const auto pos = position(me);
	
	if (allowRubberband())
	{
		//we save the position of scrollbars, mouse position and zooming level
		m_scrollPos = QPoint(m_leftRightScroll->value(), contentWidget()->verticalScrollBar()->value());
		m_origin = contentWidget()->mapFromParent(pos);
		m_rubberbandPixelsPerBar = pixelsPerBar();

		//paint the rubberband
		rubberBand()->setEnabled(true);
		rubberBand()->setGeometry(QRect(m_origin, QSize()));
		rubberBand()->show();

		//the trackView(index) and the time position where the mouse was clicked
		m_rubberBandStartTrackview = trackIndexFromSelectionPoint(pos.y());
		m_rubberbandStartTimePos = TimePos((pos.x() - m_trackHeadWidth)
											/ pixelsPerBar() * TimePos::ticksPerBar())
											+ m_currentPosition;
	}
	QWidget::mousePressEvent(me);
}




void SongEditor::mouseMoveEvent(QMouseEvent *me)
{
	m_mousePos = position(me);
	updateRubberband();
	QWidget::mouseMoveEvent(me);
}




void SongEditor::mouseReleaseEvent(QMouseEvent *me)
{
	rubberBand()->hide();
	rubberBand()->setEnabled(false);
	QWidget::mouseReleaseEvent(me);
}




void SongEditor::setMasterVolume( int new_val )
{
	updateMasterVolumeFloat( new_val );

	if (!m_mvsStatus->isVisible() && !m_song->m_loadingProject
					&& m_masterVolumeSlider->showStatus() )
	{
		m_mvsStatus->moveGlobal(m_masterVolumeSlider,
			QPoint( m_masterVolumeSlider->width() + 2, -2 ) );
		m_mvsStatus->setVisibilityTimeOut(1000);
	}
	Engine::audioEngine()->setMasterGain( new_val / 100.0f );
}




void SongEditor::showMasterVolumeFloat( void )
{
	m_mvsStatus->moveGlobal(m_masterVolumeSlider,
			QPoint( m_masterVolumeSlider->width() + 2, -2 ) );
	m_mvsStatus->show();
	updateMasterVolumeFloat( m_song->m_masterVolumeModel.value() );
}




void SongEditor::updateMasterVolumeFloat( int new_val )
{
	m_mvsStatus->setText(tr("Value: %1%").arg(new_val));
}




void SongEditor::hideMasterVolumeFloat( void )
{
	m_mvsStatus->hide();
}




void SongEditor::setMasterPitch( int new_val )
{
	updateMasterPitchFloat( new_val );
	if( m_mpsStatus->isVisible() == false && m_song->m_loadingProject == false
					&& m_masterPitchSlider->showStatus() )
	{
		m_mpsStatus->moveGlobal( m_masterPitchSlider,
			QPoint( m_masterPitchSlider->width() + 2, -2 ) );
		m_mpsStatus->setVisibilityTimeOut( 1000 );
	}
}




void SongEditor::showMasterPitchFloat( void )
{
	m_mpsStatus->moveGlobal( m_masterPitchSlider,
			QPoint( m_masterPitchSlider->width() + 2, -2 ) );
	m_mpsStatus->show();
	updateMasterPitchFloat( m_song->m_masterPitchModel.value() );
}




void SongEditor::updateMasterPitchFloat( int new_val )
{
	m_mpsStatus->setText( tr( "Value: %1 keys").arg( new_val ) );

}




void SongEditor::hideMasterPitchFloat( void )
{
	m_mpsStatus->hide();
}




void SongEditor::updateScrollBar(int len)
{
	m_leftRightScroll->setMaximum(len * TimePos::ticksPerBar());
}




static inline void animateScroll( QScrollBar *scrollBar, int newVal, bool smoothScroll )
{
	if( smoothScroll == false )
	{
		scrollBar->setValue( newVal );
	}
	else
	{
		// do smooth scroll animation using QTimeLine
		auto t = scrollBar->findChild<QTimeLine*>();
		if( t == nullptr )
		{
			t = new QTimeLine( 600, scrollBar );
			t->setFrameRange( scrollBar->value(), newVal );
			t->connect( t, SIGNAL(finished()), SLOT(deleteLater()));

			scrollBar->connect( t, SIGNAL(frameChanged(int)), SLOT(setValue(int)));

			t->start();
		}
		else
		{
			// smooth scrolling is still active, therefore just update the end frame
			t->setEndFrame( newVal );
		}
	}
}




void SongEditor::updatePosition()
{
	const TimePos& t = m_timeLine->timeline()->pos();
	const bool compactTrackButtons = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt();
	const auto widgetWidth = compactTrackButtons ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT : DEFAULT_SETTINGS_WIDGET_WIDTH;
	const auto trackOpWidth = compactTrackButtons ? TRACK_OP_WIDTH_COMPACT : TRACK_OP_WIDTH;

	if ((m_song->isPlaying() && m_song->m_playMode == Song::PlayMode::Song)
							|| m_scrollBack)
	{
		m_smoothScroll = ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt();
		const int w = width() - widgetWidth
							- trackOpWidth
							- contentWidget()->verticalScrollBar()->width(); // width of right scrollbar
		
		if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Stepped)
		{
			const auto nextPosition = m_currentPosition + w * TimePos::ticksPerBar() / pixelsPerBar();
			if (t > nextPosition || t < m_currentPosition) 
			{
				animateScroll(m_leftRightScroll, t.getTicks(), m_smoothScroll);
			}
		}
		else if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Continuous)
		{
			m_leftRightScroll->setValue(std::max(t.getTicks() - w * TimePos::ticksPerBar() / pixelsPerBar() / 2, 0.0f));
		}
		m_scrollBack = false;
	}

	updatePositionLine();
}




void SongEditor::updatePositionLine()
{
	const bool compactTrackButtons = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt();
	const auto widgetWidth = compactTrackButtons ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT : DEFAULT_SETTINGS_WIDGET_WIDTH;
	const auto trackOpWidth = compactTrackButtons ? TRACK_OP_WIDTH_COMPACT : TRACK_OP_WIDTH;
	const int x = m_timeLine->markerX(m_timeLine->timeline()->pos());
	if( x >= trackOpWidth + widgetWidth -1 )
	{
		m_positionLine->show();
		m_positionLine->move( x-( m_positionLine->width() - 1 ), m_timeLine->height() );
	}
	else
	{
		m_positionLine->hide();
	}

	m_positionLine->setFixedHeight(totalHeightOfTracks());
}




int SongEditor::calculatePixelsPerBar() const
{
	// What we need to raise 2 by to get MIN_PIXELS_PER_BAR and MAX_PIXELS_PER_BAR
	static const double minExp = std::log2(MIN_PIXELS_PER_BAR);
	static const double maxExp = std::log2(MAX_PIXELS_PER_BAR);
	static const double stepsInv = 1 / static_cast<double>(ZOOM_STEPS) * (maxExp - minExp);
	double exponent = m_zoomingModel->value() * stepsInv + minExp;

	double ppb = std::exp2(exponent);

	return static_cast<int>(std::round(ppb));
}




int SongEditor::calculateZoomSliderValue(int pixelsPerBar) const
{
	// What we need to raise 2 by to get MIN_PIXELS_PER_BAR and MAX_PIXELS_PER_BAR
	static const double minExp = std::log2(MIN_PIXELS_PER_BAR);
	static const double maxExp = std::log2(MAX_PIXELS_PER_BAR);
	double exponent = std::log2(pixelsPerBar);

	double sliderValue = (exponent - minExp) / (maxExp - minExp) * ZOOM_STEPS;

	return static_cast<int>(std::round(sliderValue));
}




void SongEditor::zoomingChanged()
{
	int ppb = calculatePixelsPerBar();
	setPixelsPerBar(ppb);

	const int visibleWidth = std::max(1, width() - m_trackHeadWidth);
	const int visibleTicks = std::max(1, static_cast<int>(std::lround(
		static_cast<double>(visibleWidth) * TimePos::ticksPerBar() / ppb)));
	m_leftRightScroll->setPageStep(visibleTicks);

	m_timeLine->setPixelsPerBar(ppb);
	realignTracks();
	updateRubberband();
	m_timeLine->setSnapSize(getSnapSize());

	emit pixelsPerBarChanged(ppb);
}


void SongEditor::selectAllClips( bool select )
{
	QVector<selectableObject *> so = select ? rubberBand()->selectableObjects() : rubberBand()->selectedObjects();
	for( int i = 0; i < so.count(); ++i )
	{
		so.at(i)->setSelected( select );
	}
}




bool SongEditor::allowRubberband() const
{
	return m_mode == EditMode::Select;
}




bool SongEditor::knifeMode() const
{
	return m_mode == EditMode::Knife;
}


bool SongEditor::abletonStyleAutomationEnabled()
{
	return ConfigManager::inst()->value("ui", "abletonstyleautomation", "0").toInt() != 0;
}


bool SongEditor::isAutomationMode() const
{
	return m_automationMode && abletonStyleAutomationEnabled();
}


bool SongEditor::isAutomationDrawMode() const
{
	return m_automationDrawMode && isAutomationMode();
}


void SongEditor::setAutomationMode(bool enabled)
{
	const bool next = enabled && abletonStyleAutomationEnabled();
	if (m_automationMode == next) { return; }
	m_automationMode = next;
	if (!m_automationMode && m_automationDrawMode)
	{
		m_automationDrawMode = false;
		emit automationDrawModeChanged(false);
	}
	emit automationModeChanged(m_automationMode);
}


void SongEditor::toggleAutomationMode()
{
	setAutomationMode(!isAutomationMode());
}


void SongEditor::setAutomationDrawMode(bool enabled)
{
	const bool next = enabled && abletonStyleAutomationEnabled();
	if (next && !m_automationMode)
	{
		setAutomationMode(true);
	}
	if (m_automationDrawMode == next) { return; }
	m_automationDrawMode = next;
	emit automationDrawModeChanged(m_automationDrawMode);
}


void SongEditor::toggleAutomationDrawMode()
{
	setAutomationDrawMode(!isAutomationDrawMode());
}




int SongEditor::trackIndexFromSelectionPoint(int yPos)
{
	const TrackView * tv = trackViewAt(yPos - m_timeLine->height());
	return tv ? indexOfTrackView(tv)
			  : yPos < m_timeLine->height() ? 0
											: trackViews().count();
}




int SongEditor::indexOfTrackView(const TrackView *tv)
{
	return static_cast<int>(std::distance(trackViews().begin(),
										  std::find(trackViews().begin(), trackViews().end(), tv)));
}




ComboBoxModel *SongEditor::snappingModel() const
{
	return m_snappingModel;
}




SongEditorWindow::SongEditorWindow(Song* song) :
	Editor(AudioRecorder::hasCaptureBackend() || Engine::audioEngine()->audioDev()->supportsCapture(), false),
	m_editor(new SongEditor(song)),
	m_crtlAction( nullptr ),
	m_snapSizeLabel( new QLabel( m_toolBar ) )
{
	setWindowTitle( tr( "Song-Editor" ) );
	setWindowIcon( embed::getIcon( "songeditor" ) );

	setCentralWidget(m_editor);
	setAcceptDrops(true);
	m_toolBar->setAcceptDrops(true);
	connect(m_toolBar, SIGNAL(dragEntered(QDragEnterEvent*)), m_editor, SLOT(dragEnterEvent(QDragEnterEvent*)));
	connect(m_toolBar, SIGNAL(dropped(QDropEvent*)), m_editor, SLOT(dropEvent(QDropEvent*)));

	// The tools' shortcuts work wherever the focus is in this window and nowhere else,
	// so the other editors are free to use the same keys for their own tools
	const auto addShortcut = [this](QAction* action, const QList<QKeySequence>& keys) {
		action->setShortcuts(keys);
		action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
		addAction(action);
	};

	// Set up buttons
	m_playAction->setToolTip(tr("Play song (Space)"));
	m_recordAction->setToolTip(tr("Record samples from Audio-device"));
	m_recordAccompanyAction->setToolTip(tr("Record samples from Audio-device while playing song or pattern track"));
	m_stopAction->setToolTip(tr( "Stop song (Space)" ));


	// Track actions
	DropToolBar *trackActionsToolBar = addDropToolBarToTop(tr("Track actions"));

	m_addPatternTrackAction = new QAction(embed::getIcon("add_pattern_track"),
									 tr("Add pattern-track"), this);

	m_addSampleTrackAction = new QAction(embed::getIcon("add_sample_track"),
										 tr("Add sample-track"), this);

	m_addAutomationTrackAction = new QAction(embed::getIcon("add_automation"),
											 tr("Add automation-track"), this);

	connect(m_addPatternTrackAction, SIGNAL(triggered()), m_editor->m_song, SLOT(addPatternTrack()));
	connect(m_addSampleTrackAction, SIGNAL(triggered()), m_editor->m_song, SLOT(addSampleTrack()));
	connect(m_addAutomationTrackAction, SIGNAL(triggered()), m_editor->m_song, SLOT(addAutomationTrack()));

	trackActionsToolBar->addAction( m_addPatternTrackAction );
	trackActionsToolBar->addAction( m_addSampleTrackAction );
	trackActionsToolBar->addAction( m_addAutomationTrackAction );
	const bool abletonEnabled = SongEditor::abletonStyleAutomationEnabled();
	m_addAutomationTrackAction->setVisible(!abletonEnabled);
	m_addAutomationTrackAction->setEnabled(!abletonEnabled);


	// Edit actions
	DropToolBar *editActionsToolBar = addDropToolBarToTop(tr("Edit actions"));

	m_editModeGroup = new ActionGroup(this);
	m_drawModeAction = m_editModeGroup->addAction(embed::getIcon("edit_draw"), tr("Draw mode (Shift+D)"));
	m_knifeModeAction = m_editModeGroup->addAction(embed::getIcon("edit_knife"),
		tr("Knife mode: split clips (Shift+K)"));
	m_selectModeAction = m_editModeGroup->addAction(embed::getIcon("edit_select"),
		tr("Edit mode: select and move (Shift+S)"));
	m_drawModeAction->setChecked(true);
	// The same keys as the tools in the Piano Roll and the Automation Editor
	addShortcut(m_drawModeAction, {keySequence(Qt::SHIFT, Qt::Key_D)});
	addShortcut(m_knifeModeAction, {keySequence(Qt::SHIFT, Qt::Key_K)});
	addShortcut(m_selectModeAction, {keySequence(Qt::SHIFT, Qt::Key_S)});

	connect(m_drawModeAction, SIGNAL(triggered()), m_editor, SLOT(setEditModeDraw()));
	connect(m_knifeModeAction, SIGNAL(triggered()), m_editor, SLOT(setEditModeKnife()));
	connect(m_selectModeAction, SIGNAL(triggered()), m_editor, SLOT(setEditModeSelect()));

	editActionsToolBar->addAction( m_drawModeAction );
	editActionsToolBar->addAction( m_knifeModeAction );
	editActionsToolBar->addAction( m_selectModeAction );

	editActionsToolBar->addSeparator();
	m_automationModeAction = new QAction(automationModeIcon(),
		tr("Toggle automation view (A / Shift+A)"), this);
	m_automationModeAction->setCheckable(true);
	m_automationModeAction->setChecked(m_editor->isAutomationMode());
	m_automationModeAction->setVisible(abletonEnabled);
	m_automationModeAction->setEnabled(abletonEnabled);
	connect(m_automationModeAction, &QAction::toggled, m_editor, &SongEditor::setAutomationMode);
	connect(m_editor, &SongEditor::automationModeChanged, m_automationModeAction, [this](bool on) {
		QSignalBlocker blocker(m_automationModeAction);
		m_automationModeAction->setChecked(on);
	});

	m_automationDrawModeAction = new QAction(automationDrawIcon(),
		tr("Toggle automation pencil/draw mode (B)\nDrag to draw across grid; Alt = freehand, Shift = stepped"), this);
	m_automationDrawModeAction->setCheckable(true);
	m_automationDrawModeAction->setChecked(m_editor->isAutomationDrawMode());
	m_automationDrawModeAction->setVisible(abletonEnabled);
	m_automationDrawModeAction->setEnabled(abletonEnabled);
	connect(m_automationDrawModeAction, &QAction::toggled, m_editor, &SongEditor::setAutomationDrawMode);
	connect(m_editor, &SongEditor::automationDrawModeChanged, m_automationDrawModeAction, [this](bool on) {
		QSignalBlocker blocker(m_automationDrawModeAction);
		m_automationDrawModeAction->setChecked(on);
	});

	connect(m_editor, &SongEditor::abletonStyleAutomationSettingChanged, this, [this](bool enabled) {
		m_addAutomationTrackAction->setVisible(!enabled);
		m_addAutomationTrackAction->setEnabled(!enabled);
		m_automationModeAction->setVisible(enabled);
		m_automationModeAction->setEnabled(enabled);
		m_automationDrawModeAction->setVisible(enabled);
		m_automationDrawModeAction->setEnabled(enabled);
		{
			QSignalBlocker blocker(m_automationModeAction);
			m_automationModeAction->setChecked(m_editor->isAutomationMode());
		}
		{
			QSignalBlocker blocker(m_automationDrawModeAction);
			m_automationDrawModeAction->setChecked(m_editor->isAutomationDrawMode());
		}
	});
	editActionsToolBar->addAction(m_automationModeAction);
	editActionsToolBar->addAction(m_automationDrawModeAction);

	if (qApp)
	{
		qApp->installEventFilter(this);
	}

	DropToolBar *timeLineToolBar = addDropToolBarToTop(tr("Timeline controls"));
	m_editor->m_timeLine->addToolButtons(timeLineToolBar);

	// Arrangement markers
	auto timeLine = m_editor->m_timeLine;
	auto addMarkerAction = new QAction(markerIcon(), tr("Add marker at playhead"), this);
	addShortcut(addMarkerAction, {QKeySequence(Qt::Key_M)});
	addMarkerAction->setToolTip(tr("Add marker at playhead (M). Double-click the marker lane to add one anywhere."));
	connect(addMarkerAction, &QAction::triggered, timeLine, [timeLine] {
		timeLine->addMarker(timeLine->timeline()->pos().quantize(1.f / 16.f));
	});
	auto previousMarkerAction = new QAction(tr("Jump to previous marker"), this);
	addShortcut(previousMarkerAction, {keySequence(Qt::ALT, Qt::Key_Left)});
	connect(previousMarkerAction, &QAction::triggered, timeLine, &TimeLineWidget::jumpToPreviousMarker);
	auto nextMarkerAction = new QAction(tr("Jump to next marker"), this);
	addShortcut(nextMarkerAction, {keySequence(Qt::ALT, Qt::Key_Right)});
	connect(nextMarkerAction, &QAction::triggered, timeLine, &TimeLineWidget::jumpToNextMarker);
	timeLineToolBar->addAction(addMarkerAction);

	// The loop points button is shared with the other editors, so its shortcut lives here
	auto toggleLoopAction = new QAction(embed::getIcon("loop_points_on"), tr("Toggle loop points"), this);
	addShortcut(toggleLoopAction, {keySequence(Qt::SHIFT, Qt::Key_L)});
	connect(toggleLoopAction, &QAction::triggered, timeLine, [timeLine] {
		timeLine->timeline()->setLoopEnabled(!timeLine->timeline()->loopEnabled());
	});

	DropToolBar *insertActionsToolBar = addDropToolBarToTop(tr("Bar insert controls"));
	// SongEditor::keyPressEvent() handles these keys. Shift+Enter inserts a bar too, which is the one to name
	// on Macs, as they have no Insert key
#ifdef LMMS_BUILD_APPLE
	const QString insertBarKey = UI_RETURN_KEY;
#else
	const QString insertBarKey = "Insert";
#endif
	m_insertBarAction = new QAction(embed::getIcon("insert_bar"), tr("Insert bar (Shift+%1)").arg(insertBarKey), this);
	m_removeBarAction = new QAction(embed::getIcon("remove_bar"), tr("Remove bar (Shift+Delete)"), this);
	insertActionsToolBar->addAction( m_insertBarAction );
	insertActionsToolBar->addAction( m_removeBarAction );
	connect(m_insertBarAction, SIGNAL(triggered()), song, SLOT(insertBar()));
	connect(m_removeBarAction, SIGNAL(triggered()), song, SLOT(removeBar()));

	DropToolBar *zoomToolBar = addDropToolBarToTop(tr("Zoom controls"));

	auto zoom_lbl = new QLabel(m_toolBar);
	zoom_lbl->setPixmap( embed::getIconPixmap( "zoom" ) );

	// Set slider zoom
	m_zoomingSlider = new AutomatableSlider(m_toolBar, tr("Zoom"));
	m_zoomingSlider->setModel(m_editor->m_zoomingModel);
	m_zoomingSlider->setOrientation(Qt::Horizontal);
	m_zoomingSlider->setPageStep(1);
	m_zoomingSlider->setFocusPolicy(Qt::NoFocus);
	m_zoomingSlider->setFixedSize(100, 26);
	m_zoomingSlider->setToolTip(tr("Zoom"));
	m_zoomingSlider->setContextMenuPolicy(Qt::NoContextMenu);
	connect(m_editor->m_zoomingModel, SIGNAL(dataChanged()), this, SLOT(updateSnapLabel()));

	zoomToolBar->addWidget( zoom_lbl );
	zoomToolBar->addWidget(m_zoomingSlider);

	// Ctrl+0 resets the zoom, see SongEditor::keyPressEvent()
	auto zoomInAction = new QAction(tr("Zoom in"), this);
	addShortcut(zoomInAction, {keySequence(Qt::CTRL, Qt::Key_Equal), keySequence(Qt::CTRL, Qt::Key_Plus)});
	connect(zoomInAction, &QAction::triggered, m_editor, [this] { m_editor->m_zoomingModel->incValue(ZOOM_KEY_STEP); });
	auto zoomOutAction = new QAction(tr("Zoom out"), this);
	addShortcut(zoomOutAction, {keySequence(Qt::CTRL, Qt::Key_Minus)});
	connect(zoomOutAction, &QAction::triggered, m_editor, [this] { m_editor->m_zoomingModel->incValue(-ZOOM_KEY_STEP); });

	DropToolBar *snapToolBar = addDropToolBarToTop(tr("Snap controls"));
	auto snap_lbl = new QLabel(m_toolBar);
	snap_lbl->setPixmap( embed::getIconPixmap( "quantize" ) );

	//Set up quantization/snapping selector
	m_snappingComboBox = new ComboBox( m_toolBar );
	m_snappingComboBox->setFixedSize( 80, ComboBox::DEFAULT_HEIGHT );
	m_snappingComboBox->setModel(m_editor->m_snappingModel);
	m_snappingComboBox->setToolTip(tr("Clip snapping size"));
	connect(m_editor->snappingModel(), SIGNAL(dataChanged()), this, SLOT(updateSnapLabel()));

	m_setProportionalSnapAction = new QAction(embed::getIcon("proportional_snap"),
											 tr("Toggle proportional snap on/off (Shift+P)"), this);
	m_setProportionalSnapAction->setCheckable(true);
	m_setProportionalSnapAction->setChecked(false);
	addShortcut(m_setProportionalSnapAction, {keySequence(Qt::SHIFT, Qt::Key_P)});
	connect(m_setProportionalSnapAction, SIGNAL(triggered()), m_editor, SLOT(toggleProportionalSnap()));
	connect(m_setProportionalSnapAction, SIGNAL(triggered()), this, SLOT(updateSnapLabel()));

	snapToolBar->addWidget( snap_lbl );
	snapToolBar->addWidget( m_snappingComboBox );
	snapToolBar->addSeparator();
	snapToolBar->addAction( m_setProportionalSnapAction );

	snapToolBar->addSeparator();
	snapToolBar->addWidget( m_snapSizeLabel );

	connect(song, SIGNAL(projectLoaded()), this, SLOT(adjustUiAfterProjectLoad()));
	connect(this, SIGNAL(resized()), m_editor, SLOT(updatePositionLine()));
}


SongEditorWindow::~SongEditorWindow()
{
	if (qApp)
	{
		qApp->removeEventFilter(this);
	}
}


bool SongEditorWindow::eventFilter(QObject* watched, QEvent* event)
{
	if (event->type() == QEvent::KeyPress && SongEditor::abletonStyleAutomationEnabled())
	{
		if (!QApplication::activeModalWidget() && !QApplication::activePopupWidget())
		{
			const auto isTextInput = [](QObject* obj) -> bool {
				return qobject_cast<QLineEdit*>(obj) != nullptr
					|| qobject_cast<QTextEdit*>(obj) != nullptr
					|| qobject_cast<QPlainTextEdit*>(obj) != nullptr
					|| qobject_cast<QAbstractSpinBox*>(obj) != nullptr;
			};

			QWidget* fw = QApplication::focusWidget();
			if (!isTextInput(watched) && !isTextInput(fw))
			{
				auto* ke = static_cast<QKeyEvent*>(event);
				if (!ke->isAutoRepeat())
				{
					const Qt::KeyboardModifiers mods = ke->modifiers()
						& (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
					if (ke->key() == Qt::Key_A && (mods == Qt::NoModifier || mods == Qt::ShiftModifier))
					{
						m_editor->toggleAutomationMode();
						ke->accept();
						return true;
					}
					if (ke->key() == Qt::Key_B && mods == Qt::NoModifier && m_editor->isAutomationMode())
					{
						const bool inSongEditor = !fw || isAncestorOf(fw) || fw == this;
						if (inSongEditor)
						{
							m_editor->toggleAutomationDrawMode();
							ke->accept();
							return true;
						}
					}
				}
			}
		}
	}
	return Editor::eventFilter(watched, event);
}

QSize SongEditorWindow::sizeHint() const
{
	return {900, 300};
}

void SongEditorWindow::updateSnapLabel(){
	if (m_setProportionalSnapAction->isChecked())
	{
		m_snapSizeLabel->setText(QString("Snap: ") + m_editor->getSnapSizeString());
		m_snappingComboBox->setToolTip(tr("Base snapping size"));
	}
	else
	{
		m_snappingComboBox->setToolTip(tr("Clip snapping size"));
		m_snapSizeLabel->clear();
	}
}




void SongEditorWindow::syncEditMode(){
	m_editModeGroup->checkedAction()->trigger();
}




void SongEditorWindow::resizeEvent(QResizeEvent *event)
{
	emit resized();
}


void SongEditorWindow::changeEvent(QEvent *event)
{
	QWidget::changeEvent(event);
	if (event->type() == QEvent::WindowStateChange)
	{
		m_editor->realignTracks();
	}
}


void SongEditorWindow::play()
{
	emit playTriggered();
	if( Engine::getSong()->playMode() != Song::PlayMode::Song )
	{
		Engine::getSong()->playSong();
	}
	else
	{
		Engine::getSong()->togglePause();
	}
}


void SongEditorWindow::record()
{
	if (auto* mw = getGUI() ? getGUI()->mainWindow() : nullptr)
	{
		auto* rec = mw->audioRecorder();
		connect(rec, &AudioRecorder::stateChanged, this, [this](AudioRecorder::State st) {
			const bool active = (st == AudioRecorder::State::Recording || st == AudioRecorder::State::CountIn
				|| st == AudioRecorder::State::WaitingForSignal);
			m_editor->m_timeLine->setRecording(active);
			m_editor->m_positionLine->setRecording(active);
		}, Qt::UniqueConnection);

		if (rec->isActive())
		{
			rec->stopRecording(false);
		}
		else
		{
			rec->startRecording(AudioRecorder::RecordingMode::Standalone);
		}
		return;
	}
	m_editor->m_song->record();
	m_editor->m_timeLine->setRecording(true);
	m_editor->m_positionLine->setRecording(true);
}




void SongEditorWindow::recordAccompany()
{
	if (auto* mw = getGUI() ? getGUI()->mainWindow() : nullptr)
	{
		auto* rec = mw->audioRecorder();
		connect(rec, &AudioRecorder::stateChanged, this, [this](AudioRecorder::State st) {
			const bool active = (st == AudioRecorder::State::Recording || st == AudioRecorder::State::CountIn
				|| st == AudioRecorder::State::WaitingForSignal);
			m_editor->m_timeLine->setRecording(active);
			m_editor->m_positionLine->setRecording(active);
		}, Qt::UniqueConnection);

		if (rec->isActive())
		{
			rec->stopRecording(false);
		}
		else
		{
			rec->startRecording(AudioRecorder::RecordingMode::OverdubWithSong);
		}
		return;
	}
	m_editor->m_song->playAndRecord();
	m_editor->m_timeLine->setRecording(true);
	m_editor->m_positionLine->setRecording(true);
}




void SongEditorWindow::stop()
{
	if (auto* mw = getGUI() ? getGUI()->mainWindow() : nullptr)
	{
		if (auto* rec = mw->audioRecorder(); rec && rec->isActive())
		{
			rec->stopRecording(false);
		}
	}
	m_editor->m_song->stop();
	if (auto* pr = getGUI()->pianoRollIfCreated()) { pr->stopRecording(); }
	m_editor->m_timeLine->setRecording(false);
	m_editor->m_positionLine->setRecording(false);
}




void SongEditorWindow::lostFocus()
{
	if( m_crtlAction )
	{
		m_crtlAction->setChecked( true );
		m_crtlAction->trigger();
	}
}




void SongEditorWindow::adjustUiAfterProjectLoad()
{
	// make sure to bring us to front as the song editor is the central
	// widget in a song and when just opening a song in order to listen to
	// it, it's very annoying to manually bring up the song editor each time
	getGUI()->mainWindow()->workspace()->setActiveSubWindow(
			qobject_cast<QMdiSubWindow *>( parentWidget() ) );
	connect( qobject_cast<SubWindow *>( parentWidget() ), SIGNAL(focusLost()), this, SLOT(lostFocus()));
	m_editor->scrolled(0);
}


} // namespace lmms::gui


