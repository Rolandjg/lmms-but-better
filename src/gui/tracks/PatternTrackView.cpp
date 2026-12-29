/*
 * PatternTrackView.cpp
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
 
#include "PatternTrackView.h"

#include <QHBoxLayout>
#include <QSpacerItem>
#include <QVBoxLayout>

#include "Engine.h"
#include "GuiApplication.h"
#include "Knob.h"
#include "LedCheckBox.h"
#include "MainWindow.h"
#include "PatternEditor.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "TrackLabelButton.h"

namespace lmms::gui
{

PatternTrackView::PatternTrackView(PatternTrack* pt, TrackContainerView* tcv) :
	TrackView(pt, tcv),
	m_patternTrack(pt)
{
	setFixedHeight( 32 );
	// drag'n'drop with pattern tracks only causes troubles (and makes no sense too), so disable it
	setAcceptDrops( false );

	m_trackLabel = new TrackLabelButton( this, getTrackSettingsWidget() );
	m_trackLabel->setIcon( embed::getIcon("pattern_track"));
	m_trackLabel->show();
	connect( m_trackLabel, SIGNAL(clicked(bool)),
			this, SLOT(clickedTrackLabel()));

	m_swingOverrideLed = new LedCheckBox(getTrackSettingsWidget(), tr("Override swing"), LedCheckBox::LedColor::Green);
	m_swingOverrideLed->setModel(pt->swingOverrideModel());
	m_swingOverrideLed->setToolTip(tr("Override global swing for this pattern"));
	m_swingOverrideLed->show();

	m_swingKnob = new Knob(KnobType::Small17, tr("SWG"), getTrackSettingsWidget(),
		Knob::LabelRendering::LegacyFixedFontSize, tr("Pattern swing"));
	m_swingKnob->setModel(pt->swingModel());
	m_swingKnob->setHintText(tr("Pattern swing:"), "%");
	m_swingKnob->setToolTip(tr("Pattern swing amount (dragging enables override)"));
	m_swingKnob->show();
	connect(m_swingKnob, &Knob::sliderPressed, this, [this]() {
		if (m_patternTrack && !m_patternTrack->swingOverrideModel()->value())
		{
			m_patternTrack->swingOverrideModel()->setValue(true);
		}
	});

	auto masterLayout = new QVBoxLayout(getTrackSettingsWidget());
	masterLayout->setContentsMargins(0, 1, 0, 0);
	auto layout = new QHBoxLayout();
	layout->setContentsMargins(3, 0, 0, 0);
	layout->setSpacing(0);
	layout->addWidget(m_trackLabel);
	layout->addStretch(1);
	layout->addWidget(m_swingOverrideLed);
	layout->addWidget(m_swingKnob);
	masterLayout->addLayout(layout);
	masterLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding));

	setModel(pt);
}




PatternTrackView::~PatternTrackView()
{
	removePatternViews();
}




void PatternTrackView::removePatternViews()
{
	// If the track was deleted first (as when a project is closed), its pattern is already gone. The lookup must not
	// add the dead track to the map again, and later another track may have the same address.
	const auto it = PatternTrack::s_infoMap.constFind(m_patternTrack);
	m_patternTrack = nullptr;
	if (it != PatternTrack::s_infoMap.constEnd())
	{
		getGUI()->patternEditor()->m_editor->removeViewsForPattern(it.value());
	}
}




bool PatternTrackView::close()
{
	removePatternViews();
	return TrackView::close();
}




void PatternTrackView::clickedTrackLabel()
{
	Engine::patternStore()->setCurrentPattern(m_patternTrack->patternIndex());
	getGUI()->mainWindow()->togglePatternEditorWin(true);
}


} // namespace lmms::gui
