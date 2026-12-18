/*
 * MidiClipView.h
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

#ifndef LMMS_GUI_MIDI_CLIP_VIEW_H
#define LMMS_GUI_MIDI_CLIP_VIEW_H

#include <QPixmap>
#include <QStaticText>
#include "ClipView.h"
#include "WheelAccumulator.h"

namespace lmms
{

class MidiClip;

namespace gui
{


class MidiClipView : public ClipView
{
	Q_OBJECT

public:
	MidiClipView( MidiClip* clip, TrackView* parent );
	~MidiClipView() override = default;

	Q_PROPERTY(QColor noteFillColor READ getNoteFillColor WRITE setNoteFillColor)
	Q_PROPERTY(QColor noteBorderColor READ getNoteBorderColor WRITE setNoteBorderColor)
	Q_PROPERTY(QColor mutedNoteFillColor READ getMutedNoteFillColor WRITE setMutedNoteFillColor)
	Q_PROPERTY(QColor mutedNoteBorderColor READ getMutedNoteBorderColor WRITE setMutedNoteBorderColor)
	Q_PROPERTY(QColor stepOnColor READ getStepOnColor WRITE setStepOnColor)
	Q_PROPERTY(QColor stepOffColor READ getStepOffColor WRITE setStepOffColor)
	Q_PROPERTY(QColor stepOffLightColor READ getStepOffLightColor WRITE setStepOffLightColor)
	Q_PROPERTY(QColor stepHighlightColor READ getStepHighlightColor WRITE setStepHighlightColor)

	QColor const & getNoteFillColor() const { return m_noteFillColor; }
	void setNoteFillColor(QColor const & color) { m_noteFillColor = color; }

	QColor const & getNoteBorderColor() const { return m_noteBorderColor; }
	void setNoteBorderColor(QColor const & color) { m_noteBorderColor = color; }

	QColor const & getMutedNoteFillColor() const { return m_mutedNoteFillColor; }
	void setMutedNoteFillColor(QColor const & color) { m_mutedNoteFillColor = color; }

	QColor const & getMutedNoteBorderColor() const { return m_mutedNoteBorderColor; }
	void setMutedNoteBorderColor(QColor const & color) { m_mutedNoteBorderColor = color; }

	QColor const & getStepOnColor() const { return m_stepOnColor; }
	void setStepOnColor(QColor const & color) { m_stepOnColor = color; }

	QColor const & getStepOffColor() const { return m_stepOffColor; }
	void setStepOffColor(QColor const & color) { m_stepOffColor = color; }

	QColor const & getStepOffLightColor() const { return m_stepOffLightColor; }
	void setStepOffLightColor(QColor const & color) { m_stepOffLightColor = color; }

	QColor const & getStepHighlightColor() const { return m_stepHighlightColor; }
	void setStepHighlightColor(QColor const & color) { m_stepHighlightColor = color; }

	// Returns true if selection can be merged and false if not
	static bool canMergeSelection(QVector<ClipView*> clipvs);
	static void mergeClips(QVector<ClipView*> clipvs);
	static void bulkClearNotesOutOfBounds(QVector<ClipView*> clipvs);

public slots:
	lmms::MidiClip* getMidiClip();
	void update() override;


protected slots:
	void openInPianoRoll();
	void setGhostInPianoRoll();
	void setGhostInAutomationEditor();

	void resetName();
	void changeName();
	void transposeSelection();
	void clearNotesOutOfBounds();
	void onClipDestroyed() override;


protected:
	void constructContextMenu( QMenu * ) override;
	void mousePressEvent( QMouseEvent * _me ) override;
	void mouseDoubleClickEvent( QMouseEvent * _me ) override;
	void paintEvent( QPaintEvent * pe ) override;
	void wheelEvent( QWheelEvent * _we ) override;


private:
	MidiClip* m_clip;
	QPixmap m_paintPixmap;

	QColor m_noteFillColor;
	QColor m_noteBorderColor;
	QColor m_mutedNoteFillColor;
	QColor m_mutedNoteBorderColor;
	QColor m_stepOnColor;
	QColor m_stepOffColor;
	QColor m_stepOffLightColor;
	QColor m_stepHighlightColor;

	QRect beatStepRowRect() const;
	int beatStepAt(const QPoint& pos) const;

	QStaticText m_staticTextName;

	bool m_legacySEPattern;

	bool isResizableBeforeStart() override { return false; }
	
	bool destructiveSplitClip(const TimePos pos) override;

private:
	WheelAccumulator m_wheelSteps;
} ;


} // namespace gui

} // namespace lmms

#endif // LMMS_GUI_MIDI_CLIP_VIEW_H
