/*
 * SampleClipView.cpp
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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
 
#include "SampleClipView.h"

#include <cmath>
#include <limits>

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPaintEvent>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QSpinBox>
#include <QWheelEvent>

#include "ConfigManager.h"
#include "FileDialog.h"
#include "FontHelper.h"
#include "GuiApplication.h"
#include "AutomationEditor.h"
#include "AudioEngine.h"
#include "embed.h"
#include "KeyboardShortcuts.h"
#include "lmms_math.h"
#include "PathUtil.h"
#include "SampleClip.h"
#include "SampleEditorWindow.h"
#include "SampleThumbnail.h"
#include "Song.h"
#include "SongEditor.h"
#include "StringPairDrag.h"
#include "TextFloat.h"
#include "TrackContainerView.h"
#include "TrackView.h"

namespace lmms::gui
{

namespace
{

constexpr int HandleRadius = 5;
constexpr int HandleHitRadius = 10;
//! Handles live in this band at the top of the clip, so the edges below still resize the clip
constexpr int HandleBand = 16;
//! The gain handle sits between the fade handles and needs room to stay clear of them
constexpr int MinWidthForGainHandle = 4 * HandleHitRadius;
//! Shorter fades have no room for a curve handle between the clip edge and the fade handle
constexpr float MinFadeWidthForCurveHandle = 24.f;
constexpr float CurveFineScale = 3.f;
constexpr float CurveZeroDetent = 0.04f;
constexpr float MinGainDb = -48.f;
constexpr float MaxGainDb = 24.f;

QString gainText(float gain)
{
	if (gain <= dbfsToAmp(MinGainDb)) { return QStringLiteral("-inf dB"); }
	const float db = ampToDbfs(gain);
	return QString("%1%2 dB").arg(db > 0.05f ? "+" : "").arg(db, 0, 'f', 1);
}

} // namespace


SampleClipView::SampleClipView( SampleClip * _clip, TrackView * _tv ) :
	ClipView( _clip, _tv ),
	m_clip( _clip ),
	m_paintPixmap(),
	m_paintPixmapXPosition(0)
{
	// update UI and tooltip
	updateSample();

	// track future changes of SampleClip
	connect(m_clip, SIGNAL(sampleChanged()), this, SLOT(updateSample()));
	connect(m_clip, &SampleClip::liveRecordingUpdated, this, &SampleClipView::update);

	connect(m_clip, SIGNAL(wasReversed()), this, SLOT(update()));

	setStyle( QApplication::style() );
}

SampleClipView::~SampleClipView()
{
	delete m_stretchHint;
}

void SampleClipView::onClipDestroyed()
{
	m_clip = nullptr;
	m_dragHandle = Handle::None;
	m_hoverHandle = Handle::None;
	m_stretchEdge = StretchEdge::None;
	m_sampleDragPending = false;
	delete m_stretchHint;
	m_stretchHint = nullptr;
	ClipView::onClipDestroyed();
}

void SampleClipView::updateSample()
{
	if (!m_clip) { return; }
	update();

	if (const auto buffer = m_clip->m_sample.buffer(); buffer != m_thumbnailBuffer)
	{
		m_sampleThumbnail = SampleThumbnail{m_clip->m_sample, !m_clip->hasSliceEffects()};
		m_thumbnailBuffer = buffer;
	}

	// set tooltip to filename so that user can see what sample this
	// sample-clip contains
	setToolTip(
		!m_clip->m_sample.sampleFile().isEmpty()
			? QString("%1\n%2")
				.arg(PathUtil::toAbsolute(m_clip->m_sample.sampleFile()),
					tr("Double-click to edit the sample, hold <%1> + scroll to slip its offset").arg(UI_ALT_KEY))
			: m_clip->m_sample.sampleSize() > 0 ? tr("Double-click to edit the sample") : tr("Double-click to open sample")
	);
}




void SampleClipView::constructContextMenu(QMenu* cm)
{
	cm->addSeparator();

	/*contextMenu.addAction( embed::getIconPixmap( "record" ),
				tr( "Set/clear record" ),
						m_clip, SLOT(toggleRecord()));*/

	auto edit = cm->addAction(embed::getIcon("edit_rename"), tr("Edit sample…"), this, &SampleClipView::editSample);
	edit->setEnabled(m_clip->m_sample.sampleSize() > 0 && !m_clip->isLiveRecording());
	auto replace = cm->addAction(embed::getIcon("sample_file"), tr("Replace sample…"), this,
		[this] { replaceSample(m_clip); });
	replace->setEnabled(!m_clip->isLiveRecording());
	cm->addAction(
		embed::getIcon("flip_x"),
		tr("Reverse sample"),
		this,
		SLOT(reverseSample())
	);
	auto resample = cm->addAction(tr("Resample BPM…"), this, &SampleClipView::resampleBpm);
	resample->setEnabled(m_clip->m_sample.sampleSize() > 0);
	auto resetOffset = cm->addAction(tr("Reset sample offset"), this, [this] {
		m_clip->addJournalCheckPoint();
		m_clip->setStartTimeOffset(0);
		m_clip->playbackPositionChanged();
		Engine::getSong()->setModified();
		update();
	});
	resetOffset->setEnabled(m_clip->startTimeOffset() != 0);

	cm->addSeparator();
	cm->addAction(tr("Fades and gain…"), this, &SampleClipView::editFadesAndGain);
	cm->addAction(tr("Normalize clip gain"), this, [this] {
		m_clip->addJournalCheckPoint();
		m_clip->normalize();
	});
	auto resetGain = cm->addAction(tr("Reset clip gain (%1)").arg(gainText(m_clip->gain())), this, [this] {
		m_clip->addJournalCheckPoint();
		m_clip->setGain(1.f);
	});
	resetGain->setEnabled(m_clip->gain() != 1.f);
	auto removeFades = cm->addAction(tr("Remove fades"), this, [this] {
		m_clip->addJournalCheckPoint();
		m_clip->setFadeIn(0);
		m_clip->setFadeOut(0);
		m_clip->setFadeInCurve(0.f);
		m_clip->setFadeOutCurve(0.f);
	});
	removeFades->setEnabled(m_clip->fadeInTicks() > 0. || m_clip->fadeOutTicks() > 0.);
	cm->addSeparator();

	cm->addAction(
		embed::getIcon("automation_ghost_note"),
		tr("Set as ghost in automation editor"),
		this,
		SLOT(setAutomationGhost())
	);

}




void SampleClipView::dragEnterEvent( QDragEnterEvent * _dee )
{
	if( StringPairDrag::processDragEnterEvent( _dee,
					"samplefile,sampledata,sampleclip_data" ) == false )
	{
		ClipView::dragEnterEvent( _dee );
	}
}






void SampleClipView::dropEvent( QDropEvent * _de )
{
	if( StringPairDrag::decodeKey( _de ) == "samplefile" )
	{
		m_clip->setSampleFile( StringPairDrag::decodeValue( _de ) );
		_de->accept();
	}
	else if( StringPairDrag::decodeKey( _de ) == "sampledata" )
	{
		m_clip->setSampleBuffer(SampleBuffer::fromBase64(StringPairDrag::decodeValue(_de)));
		m_clip->updateLength();
		update();
		_de->accept();
	}
	else if( StringPairDrag::decodeKey( _de ) == "sampleclip_data" )
	{
		QString name;
		if (auto buffer = SampleClip::decodeSampleDragData(StringPairDrag::decodeValue(_de), &name);
			buffer && !buffer->empty())
		{
			m_clip->setSampleBuffer(std::move(buffer));
			if (!name.isEmpty()) { m_clip->setName(name); }
			m_clip->updateLength();
			update();
			_de->accept();
		}
	}
	else
	{
		ClipView::dropEvent( _de );
	}
}




void SampleClipView::editFadesAndGain()
{
	// The same edits as the handles, typed in: for precise values, the keyboard, and clips too short to grab
	const float ticksPerBeat = static_cast<float>(DefaultTicksPerBar) / Engine::getSong()->getTimeSigModel().getDenominator();
	const float lengthBeats = m_clip->length() / ticksPerBeat;

	QDialog dialog(this);
	dialog.setWindowTitle(tr("Fades and gain"));
	auto layout = new QFormLayout(&dialog);
	const auto beatsBox = [&](double value) {
		auto box = new QDoubleSpinBox(&dialog);
		box->setRange(0., lengthBeats);
		box->setDecimals(2);
		box->setSingleStep(0.25);
		box->setSuffix(tr(" beats"));
		box->setValue(value / ticksPerBeat);
		return box;
	};
	auto fadeIn = beatsBox(m_clip->fadeInTicks());
	auto fadeOut = beatsBox(m_clip->fadeOutTicks());
	// The boxes round, so leave alone what isn't changed
	const double oldFadeIn = fadeIn->value();
	const double oldFadeOut = fadeOut->value();
	const auto curveBox = [&](float value) {
		auto box = new QSpinBox(&dialog);
		box->setRange(-100, 100);
		box->setSingleStep(5);
		box->setSuffix(QStringLiteral("%"));
		box->setToolTip(tr("0% is equal power, positive values are louder and negative values quieter during the fade"));
		box->setValue(static_cast<int>(std::lround(value * 100.f)));
		return box;
	};
	auto fadeInCurve = curveBox(m_clip->fadeInCurve());
	auto fadeOutCurve = curveBox(m_clip->fadeOutCurve());
	auto gain = new QDoubleSpinBox(&dialog);
	gain->setRange(MinGainDb, MaxGainDb);
	gain->setDecimals(1);
	gain->setSingleStep(0.5);
	gain->setSuffix(tr(" dB"));
	gain->setSpecialValueText(tr("-inf dB"));
	gain->setValue(m_clip->gain() <= dbfsToAmp(MinGainDb) ? MinGainDb : ampToDbfs(m_clip->gain()));
	layout->addRow(tr("Fade in:"), fadeIn);
	layout->addRow(tr("Fade in curve:"), fadeInCurve);
	layout->addRow(tr("Fade out:"), fadeOut);
	layout->addRow(tr("Fade out curve:"), fadeOutCurve);
	layout->addRow(tr("Clip gain:"), gain);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addRow(buttons);
	if (dialog.exec() != QDialog::Accepted) { return; }

	m_clip->addJournalCheckPoint();
	if (fadeIn->value() != oldFadeIn) { m_clip->setFadeInTicks(std::round(fadeIn->value() * ticksPerBeat)); }
	if (fadeOut->value() != oldFadeOut) { m_clip->setFadeOutTicks(std::round(fadeOut->value() * ticksPerBeat)); }
	m_clip->setFadeInCurve(fadeInCurve->value() / 100.f);
	m_clip->setFadeOutCurve(fadeOutCurve->value() / 100.f);
	m_clip->setGain(gain->value() <= MinGainDb ? 0.f : dbfsToAmp(static_cast<float>(gain->value())));
	update();
}




double SampleClipView::bpmFromName(const QString& name)
{
	static const auto bpmInName = QRegularExpression(R"((\d{2,3}(?:\.\d+)?)\s*bpm)", QRegularExpression::CaseInsensitiveOption);
	const auto match = bpmInName.match(PathUtil::cleanName(name));
	return match.hasMatch() ? match.captured(1).toDouble() : 0.;
}




void SampleClipView::resampleBpm()
{
	const double songBpm = Engine::getSong()->getTempo();

	// Loops are often named after their tempo ("drums_128bpm.wav"), so start from that when we can
	double originalBpm = songBpm;
	if (const double bpm = bpmFromName(m_clip->sampleFile()); bpm > 0.) { originalBpm = bpm; }

	QDialog dialog(this);
	dialog.setWindowTitle(tr("Resample BPM"));
	auto layout = new QFormLayout(&dialog);
	const auto bpmBox = [&](double value) {
		auto box = new QDoubleSpinBox(&dialog);
		box->setRange(MinTempo, MaxTempo);
		box->setDecimals(2);
		box->setSuffix(tr(" BPM"));
		box->setValue(value);
		return box;
	};
	auto original = bpmBox(originalBpm);
	auto target = bpmBox(songBpm);
	layout->addRow(tr("Original BPM:"), original);
	layout->addRow(tr("New BPM:"), target);
	auto preservePitch = new QCheckBox(tr("Preserve pitch (time-stretch)"), &dialog);
	preservePitch->setToolTip(tr("Change only the tempo. When unchecked the sample is sped up or slowed down "
		"like a turntable, which also changes its pitch."));
	preservePitch->setChecked(ConfigManager::inst()->value("ui", "resamplepreservepitch", "1").toInt());
	layout->addRow(preservePitch);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addRow(buttons);
	original->setFocus();
	original->selectAll();
	if (dialog.exec() != QDialog::Accepted) { return; }
	ConfigManager::inst()->setValue("ui", "resamplepreservepitch", QString::number(preservePitch->isChecked()));
	if (original->value() == target->value()) { return; }

	// Stretching a long sample takes a while, so show how far along it is
	QProgressDialog progress(tr("Time-stretching %1…").arg(PathUtil::cleanName(m_clip->sampleFile())), QString(), 0, 1000, this);
	progress.setWindowTitle(tr("Resample BPM"));
	progress.setWindowModality(Qt::ApplicationModal);
	progress.setMinimumDuration(500);

	m_clip->addJournalCheckPoint();
	m_clip->resample(target->value() / original->value(), preservePitch->isChecked(), [&progress](float done) {
		progress.setValue(static_cast<int>(done * progress.maximum()));
	});
	progress.reset();
	update();
}




float SampleClipView::pixelsPerTick() const
{
	return pixelsPerBar() / TimePos::ticksPerBar();
}


tick_t SampleClipView::slipStepTicks() const
{
	// About one pixel per wheel notch regardless of the grid, so zooming in allows finer adjustments
	return std::max<tick_t>(1, static_cast<tick_t>(std::lround(TimePos::ticksPerBar() / pixelsPerBar())));
}


void SampleClipView::showSlipOffsetBubble(bool canSlip)
{
	auto bubble = textFloat();
	bubble->setTitle(tr("Sample offset"));
	if (!canSlip)
	{
		bubble->setText(tr("Trim or cut clip to slip"));
	}
	else
	{
		const tick_t offsetTicks = -m_clip->startTimeOffset().getTicks();
		const int tpb = std::max(1, TimePos::ticksPerBar());
		const tick_t absTicks = std::abs(offsetTicks);
		const int bars = absTicks / tpb;
		const int remTicks = absTicks % tpb;
		const double ms = offsetTicks * Engine::framesPerTick() * 1000.0
			/ std::max<sample_rate_t>(1, Engine::audioEngine()->outputSampleRate());
		const QString sign = offsetTicks < 0 ? QStringLiteral("-") : QString();
		bubble->setText(tr("%1%2:%3 (%4 ms)")
			.arg(sign)
			.arg(bars)
			.arg(remTicks, 3, 10, QChar('0'))
			.arg(ms, 0, 'f', 0));
	}

	const int anchorX = std::clamp(mapFromGlobal(QCursor::pos()).x() + 14, 4, std::max(4, width() - 4));
	bubble->moveGlobal(this, QPoint(anchorX, height() + 2));
	bubble->show();
	bubble->setVisibilityTimeOut(1200);
}




std::pair<float, float> SampleClipView::fadeWidths() const
{
	const float w = width();
	const float fadeIn = m_clip->fadeInTicks() * pixelsPerTick();
	const float fadeOut = m_clip->fadeOutTicks() * pixelsPerTick();
	const float scale = fadeIn + fadeOut > w && w > 0.f ? w / (fadeIn + fadeOut) : 1.f;
	return {fadeIn * scale, fadeOut * scale};
}




bool SampleClipView::handleAvailable(Handle handle) const
{
	switch (handle)
	{
	case Handle::None: return false;
	case Handle::Gain: return width() > MinWidthForGainHandle;
	case Handle::FadeInCurve: return fadeWidths().first >= MinFadeWidthForCurveHandle;
	case Handle::FadeOutCurve: return fadeWidths().second >= MinFadeWidthForCurveHandle;
	default: return true;
	}
}




QPointF SampleClipView::handlePos(Handle handle) const
{
	const float ppt = pixelsPerTick();
	const float inset = HandleRadius + 2.f;
	const float y = HandleRadius + 2.f;
	switch (handle)
	{
	case Handle::FadeIn:
		return {std::clamp(m_clip->fadeIn() * ppt, inset, width() - inset), y};
	case Handle::FadeOut:
		return {std::clamp(width() - m_clip->fadeOut() * ppt, inset, width() - inset), y};
	case Handle::Gain:
		return {width() / 2.f, y};
	case Handle::FadeInCurve:
	case Handle::FadeOutCurve:
	{
		// On the curve, halfway through the fade
		const auto [fadeIn, fadeOut] = fadeWidths();
		const float w = width();
		const float x = handle == Handle::FadeInCurve ? fadeIn / 2.f : w - fadeOut / 2.f;
		const float gain = SampleClip::fadeGain(x, w, fadeIn, fadeOut, m_clip->fadeInCurve(), m_clip->fadeOutCurve());
		const float bottom = height() - BORDER_WIDTH;
		return {x, bottom - gain * (bottom - BORDER_WIDTH)};
	}
	default:
		return {};
	}
}




SampleClipView::Handle SampleClipView::handleAt(const QPoint& pos)
{
	if (fixedClips() || m_trackView->trackContainerView()->knifeMode()) { return Handle::None; }

	// Prefer the handle the cursor is closest to, so the fade handles stay reachable on short clips
	auto best = Handle::None;
	float bestDistance = std::numeric_limits<float>::max();
	for (auto handle : {Handle::FadeIn, Handle::FadeOut, Handle::Gain, Handle::FadeInCurve, Handle::FadeOutCurve})
	{
		if (!handleAvailable(handle)) { continue; }
		const QPointF delta = handlePos(handle) - pos;
		const float distance = std::hypot(delta.x(), delta.y());
		// The handles on the top edge can be grabbed anywhere in their band, the curve handles only close by
		const bool onCurve = handle == Handle::FadeInCurve || handle == Handle::FadeOutCurve;
		const bool hit = onCurve
			? distance <= HandleHitRadius
			: pos.y() <= HandleBand && std::abs(delta.x()) <= HandleHitRadius;
		if (hit && distance <= bestDistance)
		{
			best = handle;
			bestDistance = distance;
		}
	}
	return best;
}




void SampleClipView::showHandleValue(Handle handle)
{
	auto bubble = textFloat();
	const auto ticks = [](TimePos t) {
		const float beats = t * Engine::getSong()->getTimeSigModel().getDenominator() / float(DefaultTicksPerBar);
		const float ms = t * Engine::framesPerTick() * 1000.f / Engine::audioEngine()->outputSampleRate();
		return tr("%1 beats (%2 ms)").arg(beats, 0, 'f', 2).arg(ms, 0, 'f', 0);
	};
	const auto curveText = [](float curve) {
		const int percent = static_cast<int>(std::lround(curve * 100.f));
		if (percent == 0) { return tr("Equal power (0%)"); }
		return percent > 0 ? tr("+%1% (Convex)").arg(percent) : tr("%1% (Concave)").arg(percent);
	};
	switch (handle)
	{
	case Handle::FadeInCurve:
		bubble->setTitle(tr("Fade in curve"));
		bubble->setText(curveText(m_clip->fadeInCurve()));
		break;
	case Handle::FadeOutCurve:
		bubble->setTitle(tr("Fade out curve"));
		bubble->setText(curveText(m_clip->fadeOutCurve()));
		break;
	case Handle::FadeIn:
		bubble->setTitle(tr("Fade in"));
		bubble->setText(ticks(m_clip->fadeIn()));
		break;
	case Handle::FadeOut:
		bubble->setTitle(tr("Fade out"));
		bubble->setText(ticks(m_clip->fadeOut()));
		break;
	case Handle::Gain:
		bubble->setTitle(tr("Clip gain"));
		bubble->setText(gainText(m_clip->gain()));
		break;
	default:
		return;
	}
	bubble->moveGlobal(this, QPoint(width() + 2, height() + 2));
	bubble->show();
}




void SampleClipView::updateStretchBubble()
{
	const TimePos len(m_stretchTargetLength);
	const double speedPct = m_stretchTargetLength > 0
		? 100.0 * static_cast<double>(m_stretchStartLength) / m_stretchTargetLength
		: 100.0;
	auto bubble = textFloat();
	bubble->setTitle(tr("Resample length"));
	bubble->setText(tr("%1:%2 (%3%)")
		.arg(len.getBar())
		.arg(len.getTicks() % TimePos::ticksPerBar())
		.arg(speedPct, 0, 'f', 1));
	bubble->moveGlobal(this, QPoint(width() + 2, height() + 2));
	bubble->show();
}




void SampleClipView::startSampleDrag()
{
	const QPixmap thumbnail = grab(QRect(0, 0, std::min(width(), 512), height())).scaled(
		128, 128,
		Qt::KeepAspectRatio,
		Qt::SmoothTransformation);

	if (m_clip->isUnmodifiedFile())
	{
		new StringPairDrag(QStringLiteral("samplefile"), m_clip->sampleFile(), thumbnail, this);
		return;
	}

	const QString payload = m_clip->encodeSampleDragData();
	if (!payload.isEmpty())
	{
		new StringPairDrag(QStringLiteral("sampleclip_data"), payload, thumbnail, this);
	}
}




void SampleClipView::mousePressEvent( QMouseEvent * _me )
{
	if (!m_clip) { return; }
	if (_me->button() == Qt::LeftButton
		&& (_me->modifiers() & Qt::ShiftModifier)
		&& !(_me->modifiers() & Qt::ControlModifier)
		&& !fixedClips()
		&& !isSelected()
		&& !m_trackView->trackContainerView()->knifeMode()
		&& m_clip->m_sample.sampleSize() > 0
		&& m_clip->length() > 0)
	{
		StretchEdge edge = StretchEdge::None;
		if (_me->pos().x() >= width() - resizeGripWidth())
		{
			edge = StretchEdge::Right;
		}
		else if (_me->pos().x() < resizeGripWidth())
		{
			edge = StretchEdge::Left;
		}

		if (edge != StretchEdge::None)
		{
			getGUI()->songEditor()->m_editor->selectAllClips(false);
			m_stretchEdge = edge;
			m_stretchStartLength = m_clip->length();
			m_stretchTargetLength = m_stretchStartLength;
			m_stretchTargetStart = m_clip->startPosition();
			m_stretchAnchorPos = (edge == StretchEdge::Left) ? m_clip->endPosition() : m_clip->startPosition();
			m_stretchGrabOffsetX = _me->pos().x();
			setCursor(Qt::SizeHorCursor);
			updateStretchBubble();
			delete m_stretchHint;
			m_stretchHint = TextFloat::displayMessage(
				tr("Hint"),
				tr("Hold <%1> for unquantized resampling.").arg(UI_ALT_KEY),
				embed::getIconPixmap("hint"),
				0);
			return;
		}
	}

	if (_me->button() == Qt::LeftButton && !(_me->modifiers() & (Qt::ControlModifier | Qt::AltModifier)))
	{
		if (const auto handle = handleAt(_me->pos()); handle != Handle::None)
		{
			m_clip->addJournalCheckPoint();
			m_dragHandle = handle;
			m_dragStartY = _me->pos().y();
			m_dragStartGainDb = std::max(MinGainDb, ampToDbfs(std::max(m_clip->gain(), 1e-6f)));
			m_dragStartCurve = handle == Handle::FadeInCurve ? m_clip->fadeInCurve() : m_clip->fadeOutCurve();
			m_dragFine = _me->modifiers() & Qt::ShiftModifier;
			showHandleValue(handle);
			update();
			return;
		}
	}

	if (_me->button() == Qt::LeftButton
		&& (_me->modifiers() & Qt::ControlModifier)
		&& (_me->modifiers() & Qt::ShiftModifier))
	{
		if (m_clip->m_sample.sampleSize() > 0 || !m_clip->sampleFile().isEmpty())
		{
			m_sampleDragPending = true;
			m_sampleDragStartPos = _me->pos();
		}
		return;
	}
	else
	{
		if( _me->button() == Qt::MiddleButton && _me->modifiers() == Qt::ControlModifier )
		{
			auto sClip = dynamic_cast<SampleClip*>(getClip());
			if( sClip )
			{
				sClip->updateTrackClips();
			}
		}
		ClipView::mousePressEvent( _me );
	}
}




void SampleClipView::mouseMoveEvent(QMouseEvent* me)
{
	if (!m_clip) { return; }
	if (m_sampleDragPending)
	{
		if ((me->pos() - m_sampleDragStartPos).manhattanLength() >= QApplication::startDragDistance())
		{
			m_sampleDragPending = false;
			startSampleDrag();
		}
		return;
	}

	if (m_stretchEdge != StretchEdge::None)
	{
		const float ppb = pixelsPerBar();
		const int ticksPerBar = TimePos::ticksPerBar();

		if (m_stretchEdge == StretchEdge::Right)
		{
			const tick_t rawLength = static_cast<tick_t>(me->pos().x() * ticksPerBar / ppb);
			if (me->modifiers() & Qt::AltModifier)
			{
				m_stretchTargetLength = std::max<tick_t>(1, rawLength);
			}
			else
			{
				const float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();
				const TimePos snapLength(static_cast<int>(snapSize * ticksPerBar));
				const TimePos start = m_stretchAnchorPos;
				const TimePos end = TimePos(start + rawLength).quantize(snapSize);
				TimePos minEnd = start.quantize(snapSize);
				if (minEnd <= start) { minEnd += snapLength; }
				m_stretchTargetLength = std::max<tick_t>(minEnd - start, end - start);
			}
			m_stretchTargetStart = m_stretchAnchorPos;
			setFixedWidth(std::max(static_cast<int>(m_stretchTargetLength * ppb / ticksPerBar + 1), 3));
		}
		else
		{
			const int parentX = mapToParent(me->pos()).x() - m_stretchGrabOffsetX;
			const TimePos currentPos = m_trackView->trackContainerView()->currentPosition();
			const tick_t rawStart = std::max<tick_t>(0,
				currentPos.getTicks() + static_cast<tick_t>(parentX * ticksPerBar / ppb));
			TimePos newStart(rawStart);
			const TimePos endPos = m_stretchAnchorPos;

			if (me->modifiers() & Qt::AltModifier)
			{
				newStart = TimePos(std::min<tick_t>(endPos.getTicks() - 1, newStart.getTicks()));
			}
			else
			{
				const float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();
				const TimePos snapLength(static_cast<int>(snapSize * ticksPerBar));
				TimePos maxStart = endPos.quantize(snapSize);
				if (maxStart >= endPos) { maxStart -= snapLength; }
				if (maxStart < 0) { maxStart = TimePos(0); }
				newStart = TimePos(std::clamp<tick_t>(newStart.quantize(snapSize).getTicks(), 0, maxStart.getTicks()));
			}

			m_stretchTargetStart = newStart;
			m_stretchTargetLength = std::max<tick_t>(1, endPos.getTicks() - newStart.getTicks());

			const int newX = static_cast<int>((m_stretchTargetStart - currentPos) * ppb / ticksPerBar);
			const int newW = std::max(static_cast<int>(m_stretchTargetLength * ppb / ticksPerBar + 1), 3);
			move(newX, y());
			setFixedWidth(newW);
		}

		m_trackView->trackContainerView()->update();
		update();
		updateStretchBubble();
		return;
	}

	if (m_dragHandle != Handle::None)
	{
		const float ppt = pixelsPerTick();
		const int x = me->pos().x();
		switch (m_dragHandle)
		{
		case Handle::FadeIn:
			m_clip->setFadeIn(static_cast<int>(std::round(std::max(0, x) / ppt)));
			break;
		case Handle::FadeOut:
			m_clip->setFadeOut(static_cast<int>(std::round(std::max(0, width() - x) / ppt)));
			break;
		case Handle::Gain:
		{
			// Drag up for louder; hold shift for fine adjustments
			const float dbPerPixel = me->modifiers() & Qt::ShiftModifier ? 0.05f : 0.25f;
			const float db = std::clamp(m_dragStartGainDb + (m_dragStartY - me->pos().y()) * dbPerPixel, MinGainDb, MaxGainDb);
			m_clip->setGain(db <= MinGainDb ? 0.f : dbfsToAmp(db));
			break;
		}
		case Handle::FadeInCurve:
		case Handle::FadeOutCurve:
		{
			// Same feel as bending an inline automation segment: drag up to bulge, hold shift for fine adjustments
			const bool isFadeIn = m_dragHandle == Handle::FadeInCurve;
			const bool fine = me->modifiers() & Qt::ShiftModifier;
			if (fine != m_dragFine)
			{
				// Continue from here so toggling shift doesn't make the curve jump
				m_dragStartCurve = isFadeIn ? m_clip->fadeInCurve() : m_clip->fadeOutCurve();
				m_dragStartY = me->pos().y();
				m_dragFine = fine;
			}
			const float scale = std::max(44.f, height() * 0.8f) * (fine ? CurveFineScale : 1.f);
			float curve = std::clamp(m_dragStartCurve + (m_dragStartY - me->pos().y()) / scale, -1.f, 1.f);
			if (std::abs(curve) < CurveZeroDetent) { curve = 0.f; }
			if (isFadeIn) { m_clip->setFadeInCurve(curve); }
			else { m_clip->setFadeOutCurve(curve); }
			break;
		}
		default:
			break;
		}
		showHandleValue(m_dragHandle);
		return;
	}

	ClipView::mouseMoveEvent(me);

	if (!me->buttons())
	{
		const auto handle = handleAt(me->pos());
		if (handle != m_hoverHandle)
		{
			m_hoverHandle = handle;
			update();
		}
		if (handle == Handle::Gain || handle == Handle::FadeInCurve || handle == Handle::FadeOutCurve)
		{
			setCursor(Qt::SizeVerCursor);
		}
		else if (handle != Handle::None) { setCursor(Qt::SizeHorCursor); }
	}
}




#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
void SampleClipView::enterEvent(QEnterEvent* e)
#else
void SampleClipView::enterEvent(QEvent* e)
#endif
{
	m_hovered = true;
	update();
	ClipView::enterEvent(e);
}




void SampleClipView::leaveEvent(QEvent* e)
{
	m_hovered = false;
	m_hoverHandle = Handle::None;
	update();
	ClipView::leaveEvent(e);
}




void SampleClipView::mouseReleaseEvent(QMouseEvent *_me)
{
	if (!m_clip)
	{
		m_sampleDragPending = false;
		m_stretchEdge = StretchEdge::None;
		m_dragHandle = Handle::None;
		delete m_stretchHint;
		m_stretchHint = nullptr;
		return;
	}
	if (m_sampleDragPending)
	{
		m_sampleDragPending = false;
		return;
	}

	if (m_stretchEdge != StretchEdge::None)
	{
		const StretchEdge edge = m_stretchEdge;
		m_stretchEdge = StretchEdge::None;
		textFloat()->hide();
		delete m_stretchHint;
		m_stretchHint = nullptr;

		if (m_stretchTargetLength > 0 && m_stretchTargetLength != m_stretchStartLength)
		{
			const double factor = static_cast<double>(m_stretchStartLength) / m_stretchTargetLength;
			const bool preservePitch = ConfigManager::inst()->value("ui", "resamplepreservepitch", "1").toInt() != 0;

			QProgressDialog progress(tr("Time-stretching %1…").arg(PathUtil::cleanName(m_clip->sampleFile())), QString(), 0, 1000, this);
			progress.setWindowTitle(tr("Resample"));
			progress.setWindowModality(Qt::ApplicationModal);
			progress.setMinimumDuration(500);

			m_clip->addJournalCheckPoint();
			m_clip->resample(factor, preservePitch, [&progress](float done) {
				progress.setValue(static_cast<int>(done * progress.maximum()));
			});
			if (edge == StretchEdge::Left)
			{
				const tick_t anchoredStart = std::max<tick_t>(0,
					m_stretchAnchorPos.getTicks() - m_clip->length().getTicks());
				m_clip->movePosition(TimePos(anchoredStart));
			}
			progress.reset();
		}

		updatePosition();
		updateLength();
		update();
		return;
	}

	if (m_dragHandle != Handle::None)
	{
		m_dragHandle = Handle::None;
		textFloat()->hide();
		update();
		return;
	}

	if( _me->button() == Qt::MiddleButton && !_me->modifiers() )
	{
		auto sClip = dynamic_cast<SampleClip*>(getClip());
		if( sClip )
		{
			sClip->playbackPositionChanged();
		}
	}
	ClipView::mouseReleaseEvent( _me );
}




void SampleClipView::mouseDoubleClickEvent( QMouseEvent * me )
{
	if (!m_clip) { return; }
	if (m_trackView->trackContainerView()->knifeMode()) { return; }

	// Double-clicking a handle resets it
	switch (handleAt(me->pos()))
	{
	case Handle::FadeIn:
		m_clip->addJournalCheckPoint();
		m_clip->setFadeIn(0);
		m_clip->setFadeInCurve(0.f);
		return;
	case Handle::FadeOut:
		m_clip->addJournalCheckPoint();
		m_clip->setFadeOut(0);
		m_clip->setFadeOutCurve(0.f);
		return;
	case Handle::FadeInCurve:
		m_clip->addJournalCheckPoint();
		m_clip->setFadeInCurve(0.f);
		return;
	case Handle::FadeOutCurve:
		m_clip->addJournalCheckPoint();
		m_clip->setFadeOutCurve(0.f);
		return;
	case Handle::Gain:
		m_clip->addJournalCheckPoint();
		m_clip->setGain(1.f);
		return;
	default:
		break;
	}

	if (m_clip->isLiveRecording()) { return; }
	// There is nothing to edit in an empty clip, so pick a sample first
	if (m_clip->m_sample.sampleSize() == 0) { replaceSample(m_clip); }
	else { editSample(); }
}




void SampleClipView::editSample()
{
	if (m_clip) { SampleEditorWindow::open(m_clip); }
}




bool SampleClipView::replaceSample(SampleClip* clip)
{
	// The clip may be deleted while the dialog is open
	const auto guarded = QPointer<SampleClip>(clip);
	const QString selectedAudioFile = FileDialog::openAudioFile();
	if (selectedAudioFile.isEmpty() || !guarded) { return false; }

	if (!clip->hasSampleFileLoaded(selectedAudioFile))
	{
		auto sampleBuffer = SampleBuffer::fromFile(selectedAudioFile);
		if (sampleBuffer->empty()) { return false; }
		clip->addJournalCheckPoint();
		clip->setSampleBuffer(std::move(sampleBuffer));
	}
	clip->updateLength();
	return true;
}




void SampleClipView::wheelEvent(QWheelEvent* we)
{
	if (!m_clip) { we->ignore(); return; }
	if (we->modifiers() != Qt::AltModifier
		|| fixedClips()
		|| m_clip->isLiveRecording()
		|| m_clip->m_sample.sampleSize() == 0
		|| m_clip->length() <= 0)
	{
		we->ignore();
		return;
	}

	if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor
		&& SongEditor::abletonStyleAutomationEnabled()
		&& gui->songEditor()->m_editor->isAutomationMode()
		&& m_clip->getTrack() && m_clip->getTrack()->supportsInlineAutomation())
	{
		we->ignore();
		return;
	}

	we->accept();

	const int dx = we->angleDelta().x();
	const int dy = we->angleDelta().y();
	const int rawDelta = (std::abs(dy) >= std::abs(dx)) ? dy : dx;
	const int steps = m_slipWheelSteps.steps(we, rawDelta);
	if (steps == 0) { return; }

	const auto [minOff, maxOff] = m_clip->slipOffsetBounds();
	if (minOff == maxOff)
	{
		showSlipOffsetBubble(false);
		return;
	}

	if (!m_slipJournalTimer.isValid() || m_slipJournalTimer.elapsed() > 600)
	{
		m_clip->addJournalCheckPoint();
	}
	m_slipJournalTimer.restart();

	// Scroll up advances later into the underlying audio (more negative startTimeOffset)
	const tick_t deltaTicks = -static_cast<tick_t>(steps) * slipStepTicks();
	if (m_clip->slipStartTimeOffset(deltaTicks))
	{
		update();
	}
	showSlipOffsetBubble(true);
}




void SampleClipView::paintEvent( QPaintEvent * pe )
{
	if (!m_clip) { return; }
	QPainter painter( this );

	const bool covered = !m_paintPixmap.isNull()
		&& m_paintPixmap.height() == rect().height()
		&& pe->rect().left() >= m_paintPixmapXPosition
		&& pe->rect().right() < m_paintPixmapXPosition + m_paintPixmap.width();
	if (!needsUpdate() && covered)
	{
		painter.drawPixmap(m_paintPixmapXPosition, 0, m_paintPixmap);
		return;
	}

	setNeedsUpdate( false );

	const int trackViewWidth = std::max(1, getTrackView()->rect().width());
	const int clipWidth = std::max(1, width());
	const int paintLeft = std::clamp(pe->rect().left(), 0, clipWidth - 1);
	const int paintRight = std::clamp(pe->rect().right() + 1, paintLeft + 1, clipWidth);
	const int requiredWidth = paintRight - paintLeft;
	const int pixmapWidth = std::min(clipWidth, std::max(trackViewWidth * 2, requiredWidth));
	constexpr int MaxCachedPixmapWidth = 8192;
	const bool useCache = pixmapWidth <= MaxCachedPixmapWidth;

	const int idealX = paintLeft - (pixmapWidth - requiredWidth) / 2;
	m_paintPixmapXPosition = useCache
		? std::clamp(idealX, 0, std::max(0, clipWidth - pixmapWidth))
		: 0;

	// Use the clip's height to avoid artifacts when rendering while something else is overlaying the clip.
	const QRect viewPortRect = useCache
		? QRect(0, 0, pixmapWidth, rect().height())
		: pe->rect().intersected(rect());

	QPainter cachePainter;
	if (useCache)
	{
		if (m_paintPixmap.isNull() || m_paintPixmap.size() != viewPortRect.size())
		{
			m_paintPixmap = QPixmap(viewPortRect.size());
		}
		cachePainter.begin(&m_paintPixmap);
	}
	else if (!m_paintPixmap.isNull())
	{
		m_paintPixmap = QPixmap();
	}

	QPainter& p = useCache ? cachePainter : painter;

	bool muted = m_clip->getTrack()->isMuted() || m_clip->isMuted();
	bool selected = isSelected();
	const bool liveRec = m_clip->isLiveRecording();

	QLinearGradient lingrad(0, 0, 0, height());
	QColor c = liveRec ? QColor(120, 26, 36) : painter.background().color();
	if (muted) { c = c.darker(150); }
	if (selected) { c = c.darker(150); }

	lingrad.setColorAt( 1, c.darker( 300 ) );
	lingrad.setColorAt( 0, c );

	const QRect body(-m_paintPixmapXPosition, 0, width(), height());
	if (useCache)
	{
		beginClipPaint(p, m_paintPixmap, body);
	}
	else
	{
		p.setClipRect(viewPortRect);
	}

	// paint a black rectangle under the clip to prevent glitches with transparent backgrounds
	p.fillRect(viewPortRect, QColor( 0, 0, 0 ));

	if( gradient() )
	{
		p.fillRect(viewPortRect, lingrad);
	}
	else
	{
		p.fillRect(viewPortRect, c);
	}

	auto clipColor = m_clip->color().value_or(m_clip->getTrack()->color().value_or(painter.pen().brush().color()));

	p.setPen(clipColor);

	if (muted)
	{
		QColor penColor = p.pen().brush().color();
		penColor.setHsv(penColor.hsvHue(), penColor.hsvSaturation() / 4, penColor.value());
		p.setPen(penColor.darker(250));
	}
	if (selected)
	{
		p.setPen(p.pen().brush().color().darker(150));
	}

	const int spacing = BORDER_WIDTH + 1;
	const double ppb = fixedClips() ?
			( parentWidget()->width() - 2 * BORDER_WIDTH )
					/ static_cast<double>(std::max<bar_t>(1, m_clip->length().getBar())) :
								static_cast<double>(pixelsPerBar());

	const double nom = Engine::getSong()->getTimeSigModel().getNumerator();
	const double den = Engine::getSong()->getTimeSigModel().getDenominator();
	const double ticksPerBar = DefaultTicksPerBar * nom / den;
	const auto& sample = m_clip->m_sample;
	double offsetStart = m_clip->startTimeOffset().getTicks() / ticksPerBar * ppb;
	const double sampleTicks = sample.sampleSize() > 0
		? static_cast<double>(sample.sampleSize()) / Engine::framesPerTick(sample.sampleRate())
		: 0.0;
	double sampleLength = sampleTicks * ppb / ticksPerBar;
	if (m_stretchEdge != StretchEdge::None && m_stretchStartLength > 0)
	{
		const double scale = static_cast<double>(m_stretchTargetLength) / m_stretchStartLength;
		offsetStart *= scale;
		sampleLength *= scale;
	}

	const auto sampleRectX = static_cast<int>(std::llround(offsetStart)) - static_cast<int>(m_paintPixmapXPosition);
	const auto sampleRectW = std::max(1, static_cast<int>(std::llround(sampleLength)));

	if (liveRec)
	{
		// Draw incremental live-recording waveform directly from peak buckets
		const auto& peaks = m_clip->livePeaks();
		const int pixX = static_cast<int>(m_paintPixmapXPosition);
		const int drawLeft = std::max(viewPortRect.left(), -pixX + BORDER_WIDTH);
		const int drawRight = std::min(viewPortRect.right(), width() - pixX - BORDER_WIDTH);
		const int midY = height() / 2;
		const float halfH = std::max(2.0f, (height() - 2 * spacing) * 0.46f);

		// Subtle center baseline
		p.setPen(QColor(255, 140, 145, 70));
		p.drawLine(drawLeft, midY, std::max(drawLeft, drawRight), midY);

		if (!peaks.empty() && width() > 2 * BORDER_WIDTH)
		{
			const int totalClipW = std::max(1, width() - 2 * BORDER_WIDTH);
			p.setPen(QColor(255, 115, 120));
			for (int vx = drawLeft; vx <= drawRight; ++vx)
			{
				const int clipX = vx + m_paintPixmapXPosition - BORDER_WIDTH;
				if (clipX < 0 || clipX >= totalClipW) { continue; }
				const std::size_t idx0 = static_cast<std::size_t>(
					(static_cast<double>(clipX) / totalClipW) * peaks.size());
				const std::size_t idx1 = std::min(peaks.size(),
					std::max(idx0 + 1, static_cast<std::size_t>(
						(static_cast<double>(clipX + 1) / totalClipW) * peaks.size())));
				float lo = 0.0f;
				float hi = 0.0f;
				for (std::size_t k = idx0; k < idx1; ++k)
				{
					lo = std::min(lo, peaks[k].min);
					hi = std::max(hi, peaks[k].max);
				}
				const int yTop = static_cast<int>(midY - std::clamp(hi, -1.0f, 1.0f) * halfH);
				const int yBot = static_cast<int>(midY - std::clamp(lo, -1.0f, 1.0f) * halfH);
				p.drawLine(vx, yTop, vx, std::max(yTop + 1, yBot));
			}
		}
	}
	else if (sample.sampleSize() > 0)
	{
		const auto param = SampleThumbnail::VisualizeParameters{
			.sampleRect = QRect(sampleRectX, spacing, sampleRectW, height() - spacing),
			.viewportRect = viewPortRect,
			.amplification = sample.amplification(),
			.reversed = sample.reversed()
		};

		m_sampleThumbnail.visualize(param, p);
	}

	if (!liveRec)
	{
		paintFades(p, -m_paintPixmapXPosition, viewPortRect);
	}

	QString name = liveRec
		? (m_clip->name().isEmpty() ? tr("Recording...") : m_clip->name())
		: PathUtil::cleanName(m_clip->m_sample.sampleFile());
	paintTextLabel(name, p);

	paintClipFrame(p, body, c, false);

	if (liveRec)
	{
		// Recording border highlight and REC indicator matching LMMS recording crimson (#ff525c)
		p.save();
		p.setRenderHint(QPainter::Antialiasing, true);
		p.setPen(QPen(QColor(255, 82, 92), 1.5));
		p.setBrush(Qt::NoBrush);
		p.drawRect(QRectF(body).adjusted(0.75, 0.75, -0.75, -0.75));

		const int badgeX = -m_paintPixmapXPosition + 6;
		const int badgeY = height() - 15;
		if (badgeX + 42 >= 0 && badgeX < viewPortRect.width())
		{
			p.setPen(QPen(QColor(10, 11, 13), 1.0));
			p.setBrush(QColor(14, 16, 19, 210));
			p.drawRoundedRect(QRectF(badgeX, badgeY, 38, 12), 2, 2);
			p.setPen(Qt::NoPen);
			p.setBrush(QColor(255, 82, 92));
			p.drawEllipse(QPointF(badgeX + 7, badgeY + 6), 2.8, 2.8);
			p.setFont(adjustedToPixelSize(p.font(), 8));
			p.setPen(QColor(220, 226, 234));
			p.drawText(QRectF(badgeX + 12, badgeY, 24, 12), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("REC"));
		}
		p.restore();
	}

	// draw the 'muted' pixmap only if the clip was manually muted
	if( m_clip->isMuted() )
	{
		const int spacing = BORDER_WIDTH;
		const int size = 14;
		p.drawPixmap( spacing, height() - ( size + spacing ),
			embed::getIconPixmap( "muted", size, size ) );
	}

	if ( m_marker )
	{
		const int mx = m_markerPos - static_cast<int>(m_paintPixmapXPosition);
		p.setPen(markerColor());
		p.drawLine(mx, rect().bottom(), mx, rect().top());
	}
	// recording sample tracks is not possible at the moment

	/* if( m_clip->isRecord() )
	{
		p.setFont( pointSize<7>( p.font() ) );

		p.setPen( textShadowColor() );
		p.drawText( 10, p.fontMetrics().height()+1, "Rec" );
		p.setPen( textColor() );
		p.drawText( 9, p.fontMetrics().height(), "Rec" );

		p.setBrush( QBrush( textColor() ) );
		p.drawEllipse( 4, 5, 4, 4 );
	}*/

	if (useCache)
	{
		cachePainter.end();
		painter.drawPixmap(m_paintPixmapXPosition, 0, m_paintPixmap);
	}
}




void SampleClipView::paintFades(QPainter& p, int xOffset, const QRect& visibleRect)
{
	if (fixedClips()) { return; }

	const float w = width();
	// Overlapping fades are scaled down so they meet in the middle, like the audio does
	const auto [fadeInWidth, fadeOutWidth] = fadeWidths();
	const float fadeIn = fadeInWidth;
	const float fadeOut = fadeOutWidth;
	const float top = BORDER_WIDTH;
	const float bottom = height() - BORDER_WIDTH;

	p.save();
	p.translate(xOffset, 0);
	p.setRenderHint(QPainter::Antialiasing);

	// Shade the part of the clip the fades silence and outline the fade curves
	const float visLeft = std::max(0.f, static_cast<float>(visibleRect.left() - xOffset) - 2.f);
	const float visRight = std::min(w, static_cast<float>(visibleRect.right() - xOffset) + 3.f);
	const auto shade = [&](float from, float to) {
		const float drawFrom = std::max(from, visLeft);
		const float drawTo = std::min(to, visRight);
		if (drawTo - drawFrom < 1.f) { return; }
		QPainterPath curve;
		QPainterPath shadow;
		shadow.moveTo(drawFrom, top);
		for (float x = drawFrom; x <= drawTo + 0.5f; x += 1.f)
		{
			const float clampedX = std::min(x, drawTo);
			const float y = bottom - SampleClip::fadeGain(clampedX, w, fadeIn, fadeOut,
				m_clip->fadeInCurve(), m_clip->fadeOutCurve()) * (bottom - top);
			if (x == drawFrom) { curve.moveTo(clampedX, y); }
			else { curve.lineTo(clampedX, y); }
			shadow.lineTo(clampedX, y);
		}
		shadow.lineTo(drawTo, top);
		shadow.closeSubpath();
		p.fillPath(shadow, QColor(0, 0, 0, 150));
		p.strokePath(curve, QPen(QColor(255, 255, 255, 190), 1.3));
	};
	shade(0.f, fadeIn);
	shade(w - fadeOut, w);

	const double pixelsPerFrame = pixelsPerTick() / Engine::framesPerTick(m_clip->m_sample.sampleRate());
	const double contentX = m_clip->startTimeOffset() * pixelsPerTick();
	const auto edges = m_clip->sliceEdges();
	p.setPen(QPen(QColor(255, 178, 84, 150), 1));
	for (std::size_t i = 1; i + 1 < edges.size(); ++i)
	{
		const double x = contentX + edges[i] * pixelsPerFrame;
		if (x > visLeft && x < visRight) { p.drawLine(QPointF(x, top), QPointF(x, bottom)); }
	}

	// Edges between two ticks only show up when zoomed in far
	const float trimStart = m_clip->trimStart() * pixelsPerTick();
	const float trimEnd = m_clip->trimEnd() * pixelsPerTick();
	if (trimStart >= 1.f) { p.fillRect(QRectF(0, top, trimStart, bottom - top), QColor(0, 0, 0, 170)); }
	if (trimEnd >= 1.f) { p.fillRect(QRectF(w - trimEnd, top, trimEnd, bottom - top), QColor(0, 0, 0, 170)); }

	const bool dragging = m_dragHandle != Handle::None;
	if (m_hovered || dragging)
	{
		const auto drawHandle = [&](Handle handle, bool round) {
			const bool active = m_hoverHandle == handle || m_dragHandle == handle;
			const QPointF c = handlePos(handle);
			p.setPen(QPen(QColor(0, 0, 0, 200), 1));
			p.setBrush(active ? QColor(29, 226, 118) : QColor(240, 244, 248, 230));
			const QRectF r(c.x() - HandleRadius, c.y() - HandleRadius, 2 * HandleRadius, 2 * HandleRadius);
			if (round) { p.drawEllipse(r); }
			else { p.drawRect(r); }
		};
		drawHandle(Handle::FadeIn, false);
		drawHandle(Handle::FadeOut, false);
		if (handleAvailable(Handle::Gain)) { drawHandle(Handle::Gain, true); }

		// Diamonds on the curves, like the bend handles of inline automation
		for (auto handle : {Handle::FadeInCurve, Handle::FadeOutCurve})
		{
			if (!handleAvailable(handle)) { continue; }
			const bool active = m_hoverHandle == handle || m_dragHandle == handle;
			const QColor accent(125, 224, 255);
			const QPointF c = handlePos(handle);
			const float r = active ? 5.2f : 4.2f;
			p.setPen(QPen(active ? QColor(255, 255, 255) : accent, 1.5));
			p.setBrush(active ? accent : QColor(18, 22, 28, 220));
			p.drawPolygon(QPolygonF{{c + QPointF(0, -r), c + QPointF(r, 0), c + QPointF(0, r), c + QPointF(-r, 0)}});
		}
	}

	// Show a non-default clip gain as a small badge in the lower right corner
	if (m_clip->gain() != 1.f && width() > 60)
	{
		const QString text = gainText(m_clip->gain());
		p.setFont(adjustedToPixelSize(p.font(), 9));
		const QFontMetrics fm(p.font());
		const QRectF badge(w - fm.horizontalAdvance(text) - 12, bottom - fm.height() - 3, fm.horizontalAdvance(text) + 8,
			fm.height() + 1);
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(0, 0, 0, 150));
		p.drawRect(badge);
		p.setPen(m_clip->gain() > 1.f ? QColor(255, 196, 92) : QColor(220, 226, 234));
		p.drawText(badge, Qt::AlignCenter, text);
	}

	p.restore();
}




void SampleClipView::reverseSample()
{
	m_clip->reverse();
	update();
}



void SampleClipView::setAutomationGhost()
{
	auto aEditor = gui::getGUI()->automationEditor();
	aEditor->setGhostSample(m_clip);
	aEditor->parentWidget()->show();
	aEditor->show();
	aEditor->setFocus();
}

} // namespace lmms::gui
