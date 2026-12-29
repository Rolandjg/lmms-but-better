/*
 * InlineAutomationOverlay.cpp - Ableton-style inline track automation overlay widget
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

#include "InlineAutomationOverlay.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <tuple>

#include <QActionGroup>
#include <QApplication>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QInputDialog>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QWheelEvent>

#include "AudioBusHandle.h"
#include "AutomatableModel.h"
#include "AutomationEditor.h"
#include "DeprecationHelper.h"
#include "EffectChain.h"
#include "Engine.h"
#include "FunctionGeneratorDialog.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "KeyboardShortcuts.h"
#include "ProjectJournal.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "StringPairDrag.h"
#include "TextFloat.h"
#include "Track.h"
#include "TrackContainerView.h"
#include "TrackQuickActions.h"
#include "TrackView.h"
#include "embed.h"

namespace lmms::gui
{

namespace
{

constexpr int VerticalMargin = 4;
constexpr float NodeRadius = 3.5f;
constexpr float NodeHoverRadius = 5.0f;
constexpr int NodeHitRadius = 7;
constexpr int CurveHandleHitRadius = 8;
constexpr int CurveHitDistance = 6;
constexpr int RangeSelectDragThresholdPx = 6;
constexpr float FineDragScale = 4.0f;
constexpr float CurveBendFineScale = 3.0f;
constexpr float CurveZeroDetent = 0.04f;
constexpr int CurveStepPx = 2;

const QColor ActiveLineColor(29, 226, 118);
const QColor ActiveNodeFill(110, 238, 168);
const QColor BendHandleColor(125, 224, 255);
const QColor SelectionAccent(125, 224, 255);
const QColor MutedLineColor(148, 154, 164);
const QColor GhostLineColor(255, 255, 255, 44);
const QColor PreviewLineColor(86, 234, 153, 195);

// Remembered shape span (in half-bars: 1 = 1/2 bar, 2 = 1 bar, 4 = 2 bars, 8 = 4 bars)
int s_shapeLengthHalfBars = 2;

bool isDescendantOf(const QObject* obj, const QObject* ancestor)
{
	if (!obj || !ancestor) { return false; }
	for (const QObject* p = obj; p != nullptr; p = p->parent())
	{
		if (p == ancestor) { return true; }
	}
	return false;
}

QString labelForClip(const AutomationClip* clip)
{
	if (!clip) { return QObject::tr("Automation"); }
	if (!clip->objects().empty() && clip->objects().front() != nullptr)
	{
		QString dn = clip->objects().front()->displayName().trimmed();
		if (!dn.isEmpty()) { return dn; }
	}
	return clip->name();
}

float snapModelValue(float value, const AutomatableModel* model)
{
	if (!model) { return value; }
	const float step = model->step<float>();
	if (step > 0.f)
	{
		value = std::round(value / step) * step;
	}
	return std::clamp(value, model->minValue<float>(), model->maxValue<float>());
}

float evalClipValueHoldingFirst(const AutomationClip* clip, int tick)
{
	if (!clip || !clip->hasAutomation()) { return 0.f; }
	const auto& tm = clip->getTimeMap();
	if (tick < POS(tm.begin())) { return INVAL(tm.begin()); }
	return clip->valueAt(TimePos(tick));
}

CopiedAutomationPattern capturePatternFromClip(const AutomationClip* clip, int startTick, int endTick)
{
	CopiedAutomationPattern pat;
	if (!clip || endTick <= startTick) { return pat; }
	pat.lengthTicks = endTick - startTick;

	const float minV = clip->getMin();
	const float maxV = clip->getMax();
	const float span = maxV - minV;
	const auto norm = [&](float v) -> float {
		if (span <= 1e-6f) { return 0.f; }
		return std::clamp((v - minV) / span, 0.f, 1.f);
	};

	const auto& tm = clip->getTimeMap();
	if (tm.isEmpty()) { return pat; }

	// Start boundary node (capture exact node if present, otherwise sample value at startTick)
	if (const auto sIt = tm.constFind(startTick); sIt != tm.constEnd())
	{
		pat.nodes.push_back({0, norm(INVAL(sIt)), norm(OUTVAL(sIt)), CURVE(sIt)});
	}
	else
	{
		const float sv = evalClipValueHoldingFirst(clip, startTick);
		float curve = 0.f;
		auto nextIt = tm.upperBound(startTick);
		if (nextIt != tm.begin() && nextIt != tm.end())
		{
			curve = CURVE(std::prev(nextIt));
		}
		pat.nodes.push_back({0, norm(sv), norm(sv), curve});
	}

	// Interior nodes strictly inside (startTick, endTick)
	for (auto it = tm.upperBound(startTick); it != tm.end() && POS(it) < endTick; ++it)
	{
		pat.nodes.push_back({POS(it) - startTick, norm(INVAL(it)), norm(OUTVAL(it)), CURVE(it)});
	}

	// End boundary node (always capture INVAL so the next unselected segment's jump does not leak in)
	if (const auto eIt = tm.constFind(endTick); eIt != tm.constEnd())
	{
		const float endNorm = norm(INVAL(eIt));
		pat.nodes.push_back({pat.lengthTicks, endNorm, endNorm, 0.f});
	}
	else
	{
		const float ev = evalClipValueHoldingFirst(clip, endTick);
		pat.nodes.push_back({pat.lengthTicks, norm(ev), norm(ev), 0.f});
	}

	return pat;
}

float evalTimeMapHoldingFirst(
	const AutomationClip::timeMap& tm, AutomationClip::ProgressionType prog, float tension, int tick)
{
	if (tm.isEmpty()) { return 0.f; }
	if (const auto exact = tm.constFind(tick); exact != tm.constEnd())
	{
		return INVAL(exact);
	}
	const auto nextIt = tm.lowerBound(tick);
	if (nextIt == tm.constBegin()) { return INVAL(nextIt); }
	const auto prevIt = std::prev(nextIt);
	if (nextIt == tm.constEnd()) { return OUTVAL(prevIt); }

	if (prog == AutomationClip::ProgressionType::Discrete)
	{
		return OUTVAL(prevIt);
	}
	const float spanTicks = static_cast<float>(POS(nextIt) - POS(prevIt));
	if (spanTicks <= 0.f) { return OUTVAL(prevIt); }
	const float t = std::clamp(static_cast<float>(tick - POS(prevIt)) / spanTicks, 0.f, 1.f);
	if (prog == AutomationClip::ProgressionType::Linear)
	{
		const float y0 = OUTVAL(prevIt);
		const float y1 = INVAL(nextIt);
		const float curve = CURVE(prevIt);
		if (std::abs(curve) < 1e-4f) { return y0 + t * (y1 - y0); }
		const float signedCurve = (y1 >= y0) ? curve : -curve;
		return y0 + std::pow(t, std::exp2(-signedCurve * 4.0f)) * (y1 - y0);
	}
	// CubicHermite
	const float m1 = OUTTAN(prevIt) * spanTicks * tension;
	const float m2 = INTAN(nextIt) * spanTicks * tension;
	const float t2 = t * t;
	const float t3 = t2 * t;
	return (2.f * t3 - 3.f * t2 + 1.f) * OUTVAL(prevIt)
		+ (t3 - 2.f * t2 + t) * m1
		+ (-2.f * t3 + 3.f * t2) * INVAL(nextIt)
		+ (t3 - t2) * m2;
}

void eraseRangeFromTimeMap(AutomationClip::timeMap& tm, int startTick, int endTick)
{
	if (startTick > endTick) { std::swap(startTick, endTick); }
	auto it = tm.lowerBound(startTick);
	while (it != tm.end() && POS(it) <= endTick)
	{
		it = tm.erase(it);
	}
}

void applyPatternToTimeMap(
	AutomationClip* clip, AutomationClip::timeMap& tm, const CopiedAutomationPattern& pat, int destStartTick)
{
	if (!clip || pat.lengthTicks <= 0 || pat.nodes.empty()) { return; }
	destStartTick = std::max(0, destStartTick);

	const AutomatableModel* model = clip->firstObject();
	const float minV = clip->getMin();
	const float maxV = clip->getMax();
	const float span = maxV - minV;
	const auto denorm = [&](float n) -> float {
		return snapModelValue(minV + std::clamp(n, 0.f, 1.f) * span, model);
	};

	const int destEndTick = destStartTick + pat.lengthTicks;
	const auto prog = clip->progressionType();
	const float tension = clip->getTension();

	// Preserve continuity with untouched segments strictly before destStartTick and strictly after destEndTick
	const bool hasPrev = !tm.isEmpty() && POS(tm.constBegin()) < destStartTick;
	const float incomingLeft = hasPrev ? evalTimeMapHoldingFirst(tm, prog, tension, destStartTick) : 0.f;

	const auto afterEndIt = tm.upperBound(destEndTick);
	const bool hasAfter = afterEndIt != tm.end();
	float outgoingRight = 0.f;
	float outgoingRightCurve = 0.f;
	if (hasAfter)
	{
		if (const auto eIt = tm.constFind(destEndTick); eIt != tm.constEnd())
		{
			outgoingRight = OUTVAL(eIt);
			outgoingRightCurve = CURVE(eIt);
		}
		else
		{
			outgoingRight = evalTimeMapHoldingFirst(tm, prog, tension, destEndTick);
			if (afterEndIt != tm.begin())
			{
				outgoingRightCurve = CURVE(std::prev(afterEndIt));
			}
		}
	}

	eraseRangeFromTimeMap(tm, destStartTick, destEndTick);

	for (const auto& node : pat.nodes)
	{
		const int tick = destStartTick + node.relTick;
		float inV = denorm(node.normIn);
		float outV = denorm(node.normOut);
		float curve = node.curve;

		if (node.relTick == 0 && hasPrev)
		{
			inV = incomingLeft;
		}
		if (node.relTick == pat.lengthTicks && hasAfter)
		{
			outV = outgoingRight;
			curve = outgoingRightCurve;
		}

		AutomationNode n = (std::abs(inV - outV) > 1e-5f)
			? AutomationNode(clip, inV, outV, tick)
			: AutomationNode(clip, inV, tick);
		if (std::abs(curve) > 1e-5f)
		{
			n.setCurve(curve);
		}
		tm[tick] = n;
	}
}

void applyPatternToClip(AutomationClip* clip, const CopiedAutomationPattern& pat, int destStartTick)
{
	if (!clip || pat.lengthTicks <= 0 || pat.nodes.empty()) { return; }
	AutomationClip::timeMap tm = clip->getTimeMap();
	applyPatternToTimeMap(clip, tm, pat, destStartTick);
	clip->replaceTimeMap(tm);
	clip->changeLength(std::max(TimePos(4, 0), clip->timeMapLength()));
}

} // namespace

QPointer<TextFloat> InlineAutomationOverlay::s_readoutFloat = nullptr;
CopiedAutomationPattern InlineAutomationOverlay::s_clipboardPattern{};


Track* findOwningSongTrack(AutomatableModel* model)
{
	if (!model) { return nullptr; }
	Song* song = Engine::getSong();
	if (!song) { return nullptr; }

	// 1. Direct QObject parent chain (instrument params, track vol/pan/swing, env/LFO, arp/chords)
	for (QObject* p = model; p != nullptr; p = p->parent())
	{
		if (auto* t = dynamic_cast<Track*>(p))
		{
			if (t->trackContainer() == song && t->supportsInlineAutomation())
			{
				return t;
			}
			return nullptr;
		}
	}

	// 2. Track FX chains & InstrumentTrack MIDI CC knobs (whose QObject parent is not the Track)
	for (Track* t : song->tracks())
	{
		if (!t || !t->supportsInlineAutomation()) { continue; }
		if (auto* it = dynamic_cast<InstrumentTrack*>(t))
		{
			if (auto* bus = it->audioBusHandle(); bus && isDescendantOf(model, bus->effects()))
			{
				return it;
			}
			for (int i = 0; i < MidiControllerCount; ++i)
			{
				if (it->midiCCModel(i) == model) { return it; }
			}
		}
		else if (auto* st = dynamic_cast<SampleTrack*>(t))
		{
			if (auto* bus = st->audioBusHandle(); bus && isDescendantOf(model, bus->effects()))
			{
				return st;
			}
		}
	}

	return nullptr;
}


AutomationClip* showInlineAutomationForModel(AutomatableModel* model, Track* explicitTrack)
{
	if (!model) { return nullptr; }
	Track* target = explicitTrack ? explicitTrack : findOwningSongTrack(model);
	if (!target || !target->supportsInlineAutomation()) { return nullptr; }

	AutomationClip* clip = target->ensureInlineAutomation(model);
	if (!clip) { return nullptr; }

	if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor)
	{
		SongEditor* se = gui->songEditor()->m_editor;
		if (SongEditor::abletonStyleAutomationEnabled())
		{
			se->setAutomationMode(true);
		}
		for (TrackView* tv : se->trackViews())
		{
			if (tv && tv->getTrack() == target)
			{
				if (auto* ov = tv->getTrackContentWidget()->inlineAutomationOverlay())
				{
					ov->clearPreviewOverride();
				}
				se->scrollToTrackView(tv);
				break;
			}
		}
	}
	return clip;
}


void insertInlineAutomationShape(
	AutomationClip* clip, InlineAutomationShape shape, int startTick, int lengthTicks)
{
	if (!clip || lengthTicks <= 0) { return; }

	startTick = std::max(0, startTick);
	const AutomatableModel* model = clip->firstObject();
	const float minV = clip->getMin();
	const float maxV = clip->getMax();
	const float span = maxV - minV;
	const auto val = [&](float norm) -> float {
		return snapModelValue(minV + std::clamp(norm, 0.f, 1.f) * span, model);
	};

	if (clip->progressionType() == AutomationClip::ProgressionType::Discrete)
	{
		clip->setProgressionType(AutomationClip::ProgressionType::Linear);
	}

	const int endTick = startTick + lengthTicks;
	const int midTick = startTick + lengthTicks / 2;

	// Preserve continuity with segments strictly before startTick and strictly after endTick
	const auto& origTm = clip->getTimeMap();
	const bool hasPrev = !origTm.isEmpty() && POS(origTm.begin()) < startTick;
	const float incomingLeft = hasPrev ? evalClipValueHoldingFirst(clip, startTick) : 0.f;
	const auto afterEndIt = origTm.upperBound(endTick);
	const bool hasAfter = afterEndIt != origTm.end();
	float outgoingRight = 0.f;
	float outgoingRightCurve = 0.f;
	if (hasAfter)
	{
		if (const auto eIt = origTm.constFind(endTick); eIt != origTm.constEnd())
		{
			outgoingRight = OUTVAL(eIt);
			outgoingRightCurve = CURVE(eIt);
		}
		else
		{
			outgoingRight = evalClipValueHoldingFirst(clip, endTick);
			if (afterEndIt != origTm.begin())
			{
				outgoingRightCurve = CURVE(std::prev(afterEndIt));
			}
		}
	}

	clip->addJournalCheckPoint();
	clip->removeNodes(startTick, endTick);

	switch (shape)
	{
	case InlineAutomationShape::Sine1:
	case InlineAutomationShape::Sine2:
	{
		const int cycles = (shape == InlineAutomationShape::Sine2) ? 2 : 1;
		const int samples = cycles * 16;
		for (int i = 0; i <= samples; ++i)
		{
			const double frac = static_cast<double>(i) / samples;
			const int tick = startTick + static_cast<int>(std::lround(frac * lengthTicks));
			const float norm = 0.5f + 0.5f * static_cast<float>(std::sin(frac * cycles * 2.0 * std::numbers::pi));
			clip->putValue(TimePos(tick), val(norm), false, true);
		}
		break;
	}
	case InlineAutomationShape::Triangle:
		clip->putValue(TimePos(startTick), val(0.f), false, true);
		clip->putValue(TimePos(midTick), val(1.f), false, true);
		clip->putValue(TimePos(endTick), val(0.f), false, true);
		break;

	case InlineAutomationShape::RampUp:
		clip->putValue(TimePos(startTick), val(0.f), false, true);
		clip->putValue(TimePos(endTick), val(1.f), false, true);
		break;

	case InlineAutomationShape::RampDown:
		clip->putValue(TimePos(startTick), val(1.f), false, true);
		clip->putValue(TimePos(endTick), val(0.f), false, true);
		break;

	case InlineAutomationShape::ExpSwellUp:
		clip->putValue(TimePos(startTick), val(0.f), false, true);
		clip->putValue(TimePos(endTick), val(1.f), false, true);
		clip->setSegmentCurve(TimePos(startTick), -0.65f);
		break;

	case InlineAutomationShape::ExpDropDown:
		clip->putValue(TimePos(startTick), val(1.f), false, true);
		clip->putValue(TimePos(endTick), val(0.f), false, true);
		clip->setSegmentCurve(TimePos(startTick), -0.65f);
		break;

	case InlineAutomationShape::SCurveUp:
		clip->putValue(TimePos(startTick), val(0.f), false, true);
		clip->putValue(TimePos(midTick), val(0.5f), false, true);
		clip->putValue(TimePos(endTick), val(1.f), false, true);
		clip->setSegmentCurve(TimePos(startTick), -0.55f);
		clip->setSegmentCurve(TimePos(midTick), 0.55f);
		break;

	case InlineAutomationShape::SCurveDown:
		clip->putValue(TimePos(startTick), val(1.f), false, true);
		clip->putValue(TimePos(midTick), val(0.5f), false, true);
		clip->putValue(TimePos(endTick), val(0.f), false, true);
		clip->setSegmentCurve(TimePos(startTick), 0.55f);
		clip->setSegmentCurve(TimePos(midTick), -0.55f);
		break;

	case InlineAutomationShape::SquareGate:
		clip->putValues(TimePos(startTick), val(0.f), val(1.f), false, true);
		clip->putValues(TimePos(midTick), val(1.f), val(0.f), false, true);
		clip->putValue(TimePos(endTick), val(0.f), false, true);
		break;

	case InlineAutomationShape::Gate4Step:
	{
		constexpr int Pulses = 4;
		for (int i = 0; i < Pulses; ++i)
		{
			const int tOn = startTick + (i * lengthTicks) / Pulses;
			const int tOff = startTick + ((i * 2 + 1) * lengthTicks) / (Pulses * 2);
			clip->putValues(TimePos(tOn), val(0.f), val(1.f), false, true);
			clip->putValues(TimePos(tOff), val(1.f), val(0.f), false, true);
		}
		clip->putValue(TimePos(endTick), val(0.f), false, true);
		break;
	}

	case InlineAutomationShape::RandomSteps:
	{
		constexpr int Steps = 8;
		thread_local std::mt19937 rng{std::random_device{}()};
		std::uniform_real_distribution<float> dist(0.1f, 0.95f);
		float prev = val(dist(rng));
		clip->putValue(TimePos(startTick), prev, false, true);
		for (int i = 1; i < Steps; ++i)
		{
			const int tick = startTick + (i * lengthTicks) / Steps;
			const float next = val(dist(rng));
			clip->putValues(TimePos(tick), prev, next, false, true);
			prev = next;
		}
		clip->putValue(TimePos(endTick), prev, false, true);
		break;
	}
	}

	if (hasPrev)
	{
		if (const auto sIt = clip->getTimeMap().constFind(startTick); sIt != clip->getTimeMap().constEnd())
		{
			const float shapeStartOut = OUTVAL(sIt);
			const float shapeStartCurve = CURVE(sIt);
			if (std::abs(incomingLeft - shapeStartOut) > 1e-5f)
			{
				clip->putValues(TimePos(startTick), incomingLeft, shapeStartOut, false, true);
			}
			else
			{
				clip->putValue(TimePos(startTick), incomingLeft, false, true);
			}
			if (std::abs(shapeStartCurve) > 1e-5f)
			{
				clip->setSegmentCurve(TimePos(startTick), shapeStartCurve);
			}
		}
	}
	if (hasAfter)
	{
		if (const auto eIt = clip->getTimeMap().constFind(endTick); eIt != clip->getTimeMap().constEnd())
		{
			const float shapeEndIn = INVAL(eIt);
			if (std::abs(shapeEndIn - outgoingRight) > 1e-5f)
			{
				clip->putValues(TimePos(endTick), shapeEndIn, outgoingRight, false, true);
			}
			else
			{
				clip->putValue(TimePos(endTick), shapeEndIn, false, true);
			}
			if (std::abs(outgoingRightCurve) > 1e-5f)
			{
				clip->setSegmentCurve(TimePos(endTick), outgoingRightCurve);
			}
		}
	}

	clip->changeLength(std::max(TimePos(4, 0), clip->timeMapLength()));
	if (Engine::getSong()) { Engine::getSong()->setModified(); }
}


bool handleInlineAutomationDrop(TrackView* trackView, QDropEvent* de)
{
	if (!trackView || !de || !SongEditor::abletonStyleAutomationEnabled()) { return false; }
	if (trackView->trackContainerView()->fixedClips()) { return false; }
	Track* track = trackView->getTrack();
	if (!track || !track->supportsInlineAutomation()) { return false; }

	const QString type = StringPairDrag::decodeKey(de);
	if (type != QLatin1String("automatable_model")) { return false; }

	const jo_id_t id = StringPairDrag::decodeValue(de).toInt();
	JournallingObject* obj = Engine::projectJournal()->journallingObject(id);
	auto* model = dynamic_cast<AutomatableModel*>(obj);
	if (!model) { return false; }

	showInlineAutomationForModel(model, track);
	de->accept();
	return true;
}


void populateInlineAutomationMenu(
	QMenu* menu, TrackView* trackView, int insertAtTick, int insertLengthTicks)
{
	if (!menu || !trackView) { return; }
	Track* track = trackView->getTrack();
	if (!track || !track->supportsInlineAutomation()) { return; }

	SongEditor* songEditor = (getGUI() && getGUI()->songEditor()) ? getGUI()->songEditor()->m_editor : nullptr;
	InlineAutomationOverlay* overlay = trackView->getTrackContentWidget()
		? trackView->getTrackContentWidget()->inlineAutomationOverlay()
		: nullptr;

	// Selection pattern actions (when a time selection is highlighted or clipboard holds an automation pattern)
	bool addedPatternActions = false;
	if (overlay && overlay->hasTimeSelection())
	{
		menu->addAction(embed::getIcon("edit_copy"),
			QObject::tr("Duplicate selection (%1+D)").arg(UI_CTRL_KEY),
			overlay, [overlay]() { overlay->duplicateSelection(); });
		menu->addAction(embed::getIcon("edit_copy"),
			QObject::tr("Copy selection (%1+C)").arg(UI_CTRL_KEY),
			overlay, [overlay]() { overlay->copySelection(); });
		menu->addAction(embed::getIcon("edit_cut"),
			QObject::tr("Cut selection (%1+X)").arg(UI_CTRL_KEY),
			overlay, [overlay]() {
				if (overlay->copySelection()) { overlay->deleteSelection(); }
			});
		menu->addAction(embed::getIcon("edit_erase"),
			QObject::tr("Delete selection (Del)"),
			overlay, [overlay]() { overlay->deleteSelection(); });
		addedPatternActions = true;
	}
	if (overlay && InlineAutomationOverlay::hasCopiedPattern())
	{
		const int pasteTick = (insertAtTick >= 0)
			? insertAtTick
			: (overlay->hasTimeSelection() ? overlay->selectionStartTick()
				: (songEditor ? songEditor->currentPosition().getTicks() : 0));
		menu->addAction(embed::getIcon("edit_paste"),
			QObject::tr("Paste automation pattern (%1+V)").arg(UI_CTRL_KEY),
			overlay, [overlay, pasteTick]() { overlay->pasteAt(pasteTick); });
		addedPatternActions = true;
	}
	if (addedPatternActions)
	{
		menu->addSeparator();
	}

	if (songEditor)
	{
		QAction* toggleAction = menu->addAction(
			embed::getIcon("automation"),
			QObject::tr("Show automation (A / Shift+A)"));
		toggleAction->setCheckable(true);
		toggleAction->setChecked(songEditor->isAutomationMode());
		QObject::connect(toggleAction, &QAction::triggered, songEditor, [songEditor](bool checked) {
			songEditor->setAutomationMode(checked);
		});

		QAction* drawAction = menu->addAction(
			embed::getIcon("edit_draw"),
			QObject::tr("Draw mode (B)"));
		drawAction->setCheckable(true);
		drawAction->setChecked(songEditor->isAutomationDrawMode());
		QObject::connect(drawAction, &QAction::triggered, songEditor, [songEditor](bool checked) {
			songEditor->setAutomationDrawMode(checked);
		});
	}

	QPointer<Track> trackPtr(track);
	QPointer<TrackView> trackViewPtr(trackView);
	QPointer<SongEditor> songEditorPtr(songEditor);
	QPointer<InlineAutomationOverlay> overlayPtr(overlay);

	QAction* addParamAction = menu->addAction(
		embed::getIcon("add_automation"),
		QObject::tr("Add automation…"));
	QObject::connect(addParamAction, &QAction::triggered, trackView, [trackViewPtr, trackPtr]() {
		if (!trackPtr || !trackViewPtr) { return; }
		TrackAutomationDialog dialog(trackPtr, trackViewPtr->window());
		dialog.setWindowTitle(QObject::tr("Automation — %1").arg(trackPtr->name()));
		if (dialog.exec() == QDialog::Accepted && dialog.selectedModel() && trackPtr)
		{
			showInlineAutomationForModel(dialog.selectedModel(), trackPtr);
		}
	});

	// Quick parameter submenu for fast 1-click access to top parameters
	const auto allParams = collectTrackAutomatableParameters(track);
	if (!allParams.empty())
	{
		QMenu* quickMenu = menu->addMenu(QObject::tr("Quick parameters"));
		constexpr int MaxQuickParams = 12;
		int added = 0;
		for (const auto& entry : allParams)
		{
			if (!entry.model) { continue; }
			const bool hasInline = track->inlineAutomationForModel(entry.model) != nullptr;
			const QString label = hasInline
				? QStringLiteral("● %1 (%2)").arg(entry.name, entry.group)
				: QStringLiteral("%1 (%2)").arg(entry.name, entry.group);
			QAction* act = quickMenu->addAction(label);
			QPointer<AutomatableModel> modelPtr(entry.model);
			QObject::connect(act, &QAction::triggered, trackView, [modelPtr, trackPtr]() {
				if (modelPtr && trackPtr) { showInlineAutomationForModel(modelPtr, trackPtr); }
			});
			if (++added >= MaxQuickParams) { break; }
		}
		if (static_cast<int>(allParams.size()) > MaxQuickParams)
		{
			quickMenu->addSeparator();
			QAction* moreAct = quickMenu->addAction(QObject::tr("Browse all %1 parameters…").arg(allParams.size()));
			QObject::connect(moreAct, &QAction::triggered, trackView, [trackViewPtr, trackPtr]() {
				if (!trackPtr || !trackViewPtr) { return; }
				TrackAutomationDialog dialog(trackPtr, trackViewPtr->window());
				dialog.setWindowTitle(QObject::tr("Automation — %1").arg(trackPtr->name()));
				if (dialog.exec() == QDialog::Accepted && dialog.selectedModel() && trackPtr)
				{
					showInlineAutomationForModel(dialog.selectedModel(), trackPtr);
				}
			});
		}
	}

	// Ableton-style Insert Shape submenu (uses active time selection if one exists!)
	const bool useSelectionRange = (insertLengthTicks > 0 && insertAtTick >= 0);
	const int shapeStartTick = (insertAtTick >= 0)
		? insertAtTick
		: (songEditor ? songEditor->currentPosition().getTicks() : 0);
	const auto resolvedLengthTicks = [useSelectionRange, insertLengthTicks]() -> int {
		return useSelectionRange
			? insertLengthTicks
			: std::max(1, s_shapeLengthHalfBars * TimePos::ticksPerBar() / 2);
	};

	const auto ensureClipForShape = [trackPtr, overlayPtr, trackViewPtr]() -> AutomationClip* {
		if (!trackPtr) { return nullptr; }
		if (overlayPtr)
		{
			if (AutomationClip* existing = overlayPtr->activeClip()) { return existing; }
			if (AutomatableModel* disp = overlayPtr->displayedModel())
			{
				return showInlineAutomationForModel(disp, trackPtr);
			}
		}
		if (AutomationClip* existing = trackPtr->activeInlineAutomation()) { return existing; }
		if (AutomatableModel* defModel = trackPtr->defaultInlineAutomationModel())
		{
			return showInlineAutomationForModel(defModel, trackPtr);
		}
		if (!trackViewPtr) { return nullptr; }
		TrackAutomationDialog dialog(trackPtr, trackViewPtr->window());
		dialog.setWindowTitle(QObject::tr("Automation — %1").arg(trackPtr->name()));
		if (dialog.exec() == QDialog::Accepted && dialog.selectedModel() && trackPtr)
		{
			return showInlineAutomationForModel(dialog.selectedModel(), trackPtr);
		}
		return nullptr;
	};

	QMenu* shapeMenu = menu->addMenu(
		embed::getIcon("progression_cubic_hermite"),
		useSelectionRange ? QObject::tr("Insert shape into selection") : QObject::tr("Insert shape"));
	for (const auto& [shape, label] : {
		std::pair{InlineAutomationShape::Sine1, QObject::tr("Sine wave (1 cycle)")},
		std::pair{InlineAutomationShape::Sine2, QObject::tr("Sine wave (2 cycles)")},
		std::pair{InlineAutomationShape::Triangle, QObject::tr("Triangle wave")},
		std::pair{InlineAutomationShape::RampUp, QObject::tr("Ramp up (linear)")},
		std::pair{InlineAutomationShape::RampDown, QObject::tr("Ramp down (linear)")},
		std::pair{InlineAutomationShape::ExpSwellUp, QObject::tr("Exponential swell up")},
		std::pair{InlineAutomationShape::ExpDropDown, QObject::tr("Exponential drop down")},
		std::pair{InlineAutomationShape::SCurveUp, QObject::tr("S-curve up")},
		std::pair{InlineAutomationShape::SCurveDown, QObject::tr("S-curve down")},
		std::pair{InlineAutomationShape::SquareGate, QObject::tr("Square / Gate (50%)")},
		std::pair{InlineAutomationShape::Gate4Step, QObject::tr("4-step rhythmic gate")},
		std::pair{InlineAutomationShape::RandomSteps, QObject::tr("Random steps (Sample & Hold)")}})
	{
		QAction* act = shapeMenu->addAction(label);
		QObject::connect(act, &QAction::triggered, trackView,
			[ensureClipForShape, shape, shapeStartTick, resolvedLengthTicks, songEditorPtr]() {
				AutomationClip* clip = ensureClipForShape();
				if (!clip) { return; }
				insertInlineAutomationShape(clip, shape, shapeStartTick, resolvedLengthTicks());
				if (songEditorPtr && SongEditor::abletonStyleAutomationEnabled())
				{
					songEditorPtr->setAutomationMode(true);
				}
			});
	}

	if (!useSelectionRange)
	{
		shapeMenu->addSeparator();
		QMenu* lenMenu = shapeMenu->addMenu(QObject::tr("Shape length"));
		auto* lenGroup = new QActionGroup(lenMenu);
		for (const auto& [halfBars, label] : {
			std::pair{1, QObject::tr("1/2 bar")},
			std::pair{2, QObject::tr("1 bar")},
			std::pair{4, QObject::tr("2 bars")},
			std::pair{8, QObject::tr("4 bars")}})
		{
			QAction* lenAct = lenMenu->addAction(label);
			lenAct->setCheckable(true);
			lenAct->setChecked(s_shapeLengthHalfBars == halfBars);
			lenGroup->addAction(lenAct);
			QObject::connect(lenAct, &QAction::triggered, trackView, [halfBars]() {
				s_shapeLengthHalfBars = halfBars;
			});
		}
	}

	shapeMenu->addSeparator();
	QAction* funcGenAct = shapeMenu->addAction(QObject::tr("Custom shape generator…"));
	QObject::connect(funcGenAct, &QAction::triggered, trackView,
		[ensureClipForShape, shapeStartTick, resolvedLengthTicks, trackViewPtr, songEditorPtr]() {
			QPointer<AutomationClip> clipPtr(ensureClipForShape());
			if (!clipPtr || !trackViewPtr) { return; }
			const int lengthTicks = resolvedLengthTicks();
			FunctionGeneratorDialog dlg(lengthTicks, clipPtr->getMin(), clipPtr->getMax(), trackViewPtr->window());
			if (dlg.exec() == QDialog::Accepted && clipPtr)
			{
				const auto nodes = dlg.generator().build(lengthTicks);
				const int endTick = shapeStartTick + lengthTicks;
				const auto& origTm = clipPtr->getTimeMap();
				const bool hasPrev = !origTm.isEmpty() && POS(origTm.begin()) < shapeStartTick;
				const float incomingLeft = hasPrev ? evalClipValueHoldingFirst(clipPtr, shapeStartTick) : 0.f;
				const auto afterEndIt = origTm.upperBound(endTick);
				const bool hasAfter = afterEndIt != origTm.end();
				float outgoingRight = 0.f;
				float outgoingRightCurve = 0.f;
				if (hasAfter)
				{
					if (const auto eIt = origTm.constFind(endTick); eIt != origTm.constEnd())
					{
						outgoingRight = OUTVAL(eIt);
						outgoingRightCurve = CURVE(eIt);
					}
					else
					{
						outgoingRight = evalClipValueHoldingFirst(clipPtr, endTick);
						if (afterEndIt != origTm.begin())
						{
							outgoingRightCurve = CURVE(std::prev(afterEndIt));
						}
					}
				}

				clipPtr->addJournalCheckPoint();
				clipPtr->removeNodes(shapeStartTick, endTick);
				for (const auto& n : nodes)
				{
					clipPtr->putValues(TimePos(shapeStartTick + static_cast<int>(std::lround(n.tick))), n.in, n.out, false, true);
				}
				if (hasPrev)
				{
					if (const auto sIt = clipPtr->getTimeMap().constFind(shapeStartTick); sIt != clipPtr->getTimeMap().constEnd())
					{
						const float startOut = OUTVAL(sIt);
						if (std::abs(incomingLeft - startOut) > 1e-5f)
						{
							clipPtr->putValues(TimePos(shapeStartTick), incomingLeft, startOut, false, true);
						}
						else
						{
							clipPtr->putValue(TimePos(shapeStartTick), incomingLeft, false, true);
						}
					}
				}
				if (hasAfter)
				{
					if (const auto eIt = clipPtr->getTimeMap().constFind(endTick); eIt != clipPtr->getTimeMap().constEnd())
					{
						const float endIn = INVAL(eIt);
						if (std::abs(endIn - outgoingRight) > 1e-5f)
						{
							clipPtr->putValues(TimePos(endTick), endIn, outgoingRight, false, true);
						}
						else
						{
							clipPtr->putValue(TimePos(endTick), endIn, false, true);
						}
						if (std::abs(outgoingRightCurve) > 1e-5f)
						{
							clipPtr->setSegmentCurve(TimePos(endTick), outgoingRightCurve);
						}
					}
				}
				if (clipPtr->progressionType() == AutomationClip::ProgressionType::Discrete)
				{
					clipPtr->setProgressionType(AutomationClip::ProgressionType::Linear);
				}
				clipPtr->changeLength(std::max(TimePos(4, 0), clipPtr->timeMapLength()));
				if (Engine::getSong()) { Engine::getSong()->setModified(); }
				if (songEditorPtr && SongEditor::abletonStyleAutomationEnabled())
				{
					songEditorPtr->setAutomationMode(true);
				}
			}
		});

	const auto automations = track->inlineAutomations();
	AutomationClip* active = overlay ? overlay->activeClip() : track->activeInlineAutomation();

	if (!automations.empty())
	{
		menu->addSeparator();

		auto* laneGroup = new QActionGroup(menu);
		laneGroup->setExclusive(true);
		for (AutomationClip* clip : automations)
		{
			if (!clip) { continue; }
			QString title = QStringLiteral("● %1").arg(labelForClip(clip));
			if (clip->isMuted())
			{
				title += QObject::tr(" (muted)");
			}
			QAction* laneAct = menu->addAction(title);
			laneAct->setCheckable(true);
			laneAct->setChecked(clip == active);
			laneGroup->addAction(laneAct);
			QPointer<AutomationClip> clipPtr(clip);
			QObject::connect(laneAct, &QAction::triggered, trackView, [trackPtr, clipPtr, overlayPtr, songEditorPtr]() {
				if (!trackPtr || !clipPtr) { return; }
				trackPtr->setActiveInlineAutomation(clipPtr);
				if (overlayPtr) { overlayPtr->clearPreviewOverride(); }
				if (songEditorPtr && SongEditor::abletonStyleAutomationEnabled())
				{
					songEditorPtr->setAutomationMode(true);
				}
			});
		}

		if (automations.size() >= 2)
		{
			menu->addSeparator();
			QAction* prevAct = menu->addAction(QObject::tr("Previous automation (%1+Scroll)").arg(UI_ALT_KEY));
			QObject::connect(prevAct, &QAction::triggered, trackView, [trackPtr, songEditorPtr]() {
				if (!trackPtr) { return; }
				trackPtr->cycleInlineAutomation(-1);
				if (songEditorPtr && SongEditor::abletonStyleAutomationEnabled())
				{
					songEditorPtr->setAutomationMode(true);
				}
			});
			QAction* nextAct = menu->addAction(QObject::tr("Next automation (%1+Scroll)").arg(UI_ALT_KEY));
			QObject::connect(nextAct, &QAction::triggered, trackView, [trackPtr, songEditorPtr]() {
				if (!trackPtr) { return; }
				trackPtr->cycleInlineAutomation(1);
				if (songEditorPtr && SongEditor::abletonStyleAutomationEnabled())
				{
					songEditorPtr->setAutomationMode(true);
				}
			});
		}

		if (active)
		{
			menu->addSeparator();

			using Progression = AutomationClip::ProgressionType;
			QMenu* interpMenu = menu->addMenu(embed::getIcon("progression_linear"), QObject::tr("Interpolation"));
			auto* interpGroup = new QActionGroup(interpMenu);
			QPointer<AutomationClip> activePtr(active);
			for (const auto& [type, icon, text] : {
				std::tuple{Progression::Linear, "progression_linear", QObject::tr("Linear / Curved segments")},
				std::tuple{Progression::CubicHermite, "progression_cubic_hermite", QObject::tr("Cubic Hermite")},
				std::tuple{Progression::Discrete, "progression_discrete", QObject::tr("Discrete (Stepped)")}})
			{
				QAction* act = interpMenu->addAction(embed::getIcon(icon), text);
				act->setCheckable(true);
				act->setChecked(active->progressionType() == type);
				interpGroup->addAction(act);
				QObject::connect(act, &QAction::triggered, trackView, [activePtr, type = type]() {
					if (!activePtr) { return; }
					activePtr->addJournalCheckPoint();
					activePtr->setProgressionType(type);
					if (Engine::getSong()) { Engine::getSong()->setModified(); }
				});
			}

			QAction* muteAct = menu->addAction(embed::getIcon("muted"), QObject::tr("Mute this automation"));
			muteAct->setCheckable(true);
			muteAct->setChecked(active->isMuted());
			QObject::connect(muteAct, &QAction::triggered, trackView, [activePtr](bool checked) {
				if (!activePtr) { return; }
				activePtr->addJournalCheckPoint();
				activePtr->setMuted(checked);
				if (Engine::getSong()) { Engine::getSong()->setModified(); }
			});

			QAction* clearAct = menu->addAction(embed::getIcon("edit_erase"), QObject::tr("Clear automation points"));
			QObject::connect(clearAct, &QAction::triggered, trackView, [activePtr]() {
				if (!activePtr) { return; }
				activePtr->addJournalCheckPoint();
				activePtr->clear();
				if (Engine::getSong()) { Engine::getSong()->setModified(); }
			});

			QAction* openEditorAct = menu->addAction(embed::getIcon("automation"), QObject::tr("Open in Automation Editor"));
			QObject::connect(openEditorAct, &QAction::triggered, trackView, [activePtr]() {
				if (!activePtr || !getGUI()) { return; }
				activePtr->changeLength(std::max(TimePos(4, 0), activePtr->timeMapLength()));
				getGUI()->automationEditor()->open(activePtr);
			});

			QAction* removeAct = menu->addAction(embed::getIcon("cancel"), QObject::tr("Remove this automation"));
			QObject::connect(removeAct, &QAction::triggered, trackView, [trackPtr, activePtr]() {
				if (!trackPtr || !activePtr) { return; }
				trackPtr->removeInlineAutomation(activePtr);
			});
		}
	}
}


InlineAutomationOverlay::InlineAutomationOverlay(TrackView* trackView, QWidget* parent)
	: QWidget(parent)
	, m_trackView(trackView)
{
	setAttribute(Qt::WA_NoSystemBackground, false);
	setAutoFillBackground(false);
	setFocusPolicy(Qt::ClickFocus);
	setMouseTracking(true);
	setAcceptDrops(true);

	if (Track* t = track())
	{
		connect(t, &Track::inlineAutomationsChanged, this, &InlineAutomationOverlay::onTrackAutomationsChanged);
		connect(t, &Track::activeInlineAutomationChanged, this, &InlineAutomationOverlay::onTrackAutomationsChanged);
	}

	if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor)
	{
		SongEditor* se = gui->songEditor()->m_editor;
		connect(se, &SongEditor::automationModeChanged, this, &InlineAutomationOverlay::onAutomationModeChanged);
		connect(se, &SongEditor::automationDrawModeChanged, this, [this](bool) { update(); });
		connect(se, &SongEditor::abletonStyleAutomationSettingChanged, this, [this](bool) {
			syncVisibility();
		});
		connect(se, &SongEditor::pixelsPerBarChanged, this, [this](float) { update(); });
	}

	reconnectWatchedClip();
	reconnectPreviewModel();
	syncVisibility();
}


InlineAutomationOverlay::~InlineAutomationOverlay()
{
	if (m_dragMode == DragMode::Node && m_dragClip)
	{
		m_dragClip->applyDragValue();
	}
	hideNodeReadout();
}


Track* InlineAutomationOverlay::track() const
{
	return m_trackView ? m_trackView->getTrack() : nullptr;
}


bool InlineAutomationOverlay::isDrawMode() const
{
	auto* gui = getGUI();
	SongEditor* se = (gui && gui->songEditor()) ? gui->songEditor()->m_editor : nullptr;
	return se && se->isAutomationDrawMode();
}


AutomationClip* InlineAutomationOverlay::activeClip() const
{
	if (m_previewOverrideModel)
	{
		if (Track* t = track())
		{
			return t->inlineAutomationForModel(m_previewOverrideModel);
		}
	}
	Track* t = track();
	return t ? t->activeInlineAutomation() : nullptr;
}


AutomatableModel* InlineAutomationOverlay::displayedModel() const
{
	if (AutomationClip* clip = activeClip())
	{
		if (!clip->objects().empty() && clip->objects().front() != nullptr)
		{
			return clip->objects().front();
		}
	}
	if (m_previewOverrideModel)
	{
		return m_previewOverrideModel;
	}
	if (Track* t = track())
	{
		return t->defaultInlineAutomationModel();
	}
	return nullptr;
}


void InlineAutomationOverlay::clearPreviewOverride()
{
	if (!m_previewOverrideModel) { return; }
	m_previewOverrideModel.clear();
	reconnectWatchedClip();
	reconnectPreviewModel();
	update();
}


void InlineAutomationOverlay::setTimeSelection(int startTick, int endTick)
{
	startTick = std::max(0, startTick);
	endTick = std::max(0, endTick);
	if (startTick > endTick) { std::swap(startTick, endTick); }
	if (endTick <= startTick)
	{
		clearTimeSelection();
		return;
	}
	if (m_selStartTick == startTick && m_selEndTick == endTick) { return; }
	m_selStartTick = startTick;
	m_selEndTick = endTick;
	update();
}


void InlineAutomationOverlay::clearTimeSelection()
{
	if (m_selStartTick < 0 && m_selEndTick < 0) { return; }
	m_selStartTick = -1;
	m_selEndTick = -1;
	m_hoverSelection = false;
	update();
}


bool InlineAutomationOverlay::hasCopiedPattern()
{
	return s_clipboardPattern.lengthTicks > 0 && !s_clipboardPattern.nodes.empty();
}


bool InlineAutomationOverlay::copySelection()
{
	if (!hasTimeSelection()) { return false; }
	const AutomationClip* clip = activeClip();
	if (!clip || !clip->hasAutomation()) { return false; }

	s_clipboardPattern = capturePatternFromClip(clip, m_selStartTick, m_selEndTick);
	return hasCopiedPattern();
}


bool InlineAutomationOverlay::pasteAt(int destTick)
{
	if (!hasCopiedPattern()) { return false; }
	AutomationClip* clip = activeClip();
	if (!clip)
	{
		if (AutomatableModel* preview = displayedModel(); preview && track())
		{
			m_previewOverrideModel.clear();
			clip = track()->ensureInlineAutomation(preview);
		}
	}
	if (!clip) { return false; }

	destTick = std::max(0, destTick);
	clip->addJournalCheckPoint();
	applyPatternToClip(clip, s_clipboardPattern, destTick);
	setTimeSelection(destTick, destTick + s_clipboardPattern.lengthTicks);
	if (Engine::getSong()) { Engine::getSong()->setModified(); }
	update();
	return true;
}


bool InlineAutomationOverlay::duplicateSelection()
{
	if (!hasTimeSelection()) { return false; }
	AutomationClip* clip = activeClip();
	if (!clip || !clip->hasAutomation()) { return false; }

	const CopiedAutomationPattern pat = capturePatternFromClip(clip, m_selStartTick, m_selEndTick);
	if (pat.lengthTicks <= 0 || pat.nodes.empty()) { return false; }

	const int destStart = m_selEndTick;
	clip->addJournalCheckPoint();
	applyPatternToClip(clip, pat, destStart);
	setTimeSelection(destStart, destStart + pat.lengthTicks);
	if (Engine::getSong()) { Engine::getSong()->setModified(); }
	update();
	return true;
}


bool InlineAutomationOverlay::deleteSelection()
{
	if (!hasTimeSelection()) { return false; }
	AutomationClip* clip = activeClip();
	if (!clip || !clip->hasAutomation()) { return false; }

	clip->addJournalCheckPoint();
	clip->removeNodes(m_selStartTick, m_selEndTick);
	if (Engine::getSong()) { Engine::getSong()->setModified(); }
	update();
	return true;
}


void InlineAutomationOverlay::cycleDisplayedParameter(int delta)
{
	Track* t = track();
	if (!t || delta == 0) { return; }

	const auto existing = t->inlineAutomations();
	if (existing.size() >= 2)
	{
		m_previewOverrideModel.clear();
		t->cycleInlineAutomation(delta);
		reconnectWatchedClip();
		reconnectPreviewModel();
		update();
		return;
	}

	std::vector<AutomatableModel*> candidates;
	if (!existing.empty() && existing.front() && !existing.front()->objects().empty() && existing.front()->objects().front())
	{
		candidates.push_back(existing.front()->objects().front());
	}
	if (AutomatableModel* defModel = t->defaultInlineAutomationModel())
	{
		if (std::find(candidates.begin(), candidates.end(), defModel) == candidates.end())
		{
			candidates.push_back(defModel);
		}
	}
	constexpr std::size_t MaxPreviewCandidates = 10;
	for (const auto& entry : collectTrackAutomatableParameters(t))
	{
		if (!entry.model) { continue; }
		if (std::find(candidates.begin(), candidates.end(), entry.model) == candidates.end())
		{
			candidates.push_back(entry.model);
			if (candidates.size() >= MaxPreviewCandidates) { break; }
		}
	}

	if (candidates.size() < 2) { return; }

	AutomatableModel* cur = displayedModel();
	int idx = 0;
	for (int i = 0; i < static_cast<int>(candidates.size()); ++i)
	{
		if (candidates[i] == cur)
		{
			idx = i;
			break;
		}
	}
	const int n = static_cast<int>(candidates.size());
	const int nextIdx = ((idx + delta) % n + n) % n;
	AutomatableModel* nextModel = candidates[nextIdx];

	if (AutomationClip* existingClip = t->inlineAutomationForModel(nextModel))
	{
		m_previewOverrideModel.clear();
		t->setActiveInlineAutomation(existingClip);
	}
	else
	{
		m_previewOverrideModel = nextModel;
	}
	reconnectWatchedClip();
	reconnectPreviewModel();
	update();
}


bool InlineAutomationOverlay::handleAltWheelSwitch(QWheelEvent* we)
{
	if (!we || !SongEditor::abletonStyleAutomationEnabled()) { return false; }
	auto* gui = getGUI();
	SongEditor* se = (gui && gui->songEditor()) ? gui->songEditor()->m_editor : nullptr;
	if (!se || !se->isAutomationMode()) { return false; }

	if (we->modifiers() != Qt::AltModifier) { return false; }

	const int rawDelta = we->angleDelta().y() != 0 ? we->angleDelta().y() : we->angleDelta().x();
	const int steps = m_altWheelSteps.steps(we, rawDelta);
	if (steps != 0)
	{
		cycleDisplayedParameter(steps < 0 ? 1 : -1);
	}
	we->accept();
	return true;
}


void InlineAutomationOverlay::syncVisibility()
{
	auto* gui = getGUI();
	SongEditor* se = (gui && gui->songEditor()) ? gui->songEditor()->m_editor : nullptr;
	const bool shouldShow = se
		&& SongEditor::abletonStyleAutomationEnabled()
		&& se->isAutomationMode()
		&& m_trackView
		&& !m_trackView->trackContainerView()->fixedClips()
		&& track()
		&& track()->supportsInlineAutomation();

	if (shouldShow)
	{
		if (parentWidget())
		{
			setGeometry(parentWidget()->rect());
		}
		show();
		raise();
		update();
	}
	else
	{
		if (m_dragMode == DragMode::Node && m_dragClip)
		{
			m_dragClip->applyDragValue();
		}
		hideNodeReadout();
		m_dragMode = DragMode::None;
		m_dragNode.reset();
		m_dragClip.clear();
		m_moveOrigTimeMap.clear();
		m_hoverNode.reset();
		m_hoverSegment.reset();
		m_hoverCurveHandle = false;
		m_hoverCurve = false;
		m_hoverSelection = false;
		m_hoverHud = HudHit::None;
		hide();
	}
}


void InlineAutomationOverlay::onAutomationModeChanged(bool)
{
	syncVisibility();
}


void InlineAutomationOverlay::onTrackAutomationsChanged()
{
	if (m_dragMode == DragMode::Node && m_dragClip)
	{
		m_dragClip->applyDragValue();
	}
	hideNodeReadout();
	m_dragMode = DragMode::None;
	m_dragNode.reset();
	m_dragClip.clear();
	m_moveOrigTimeMap.clear();
	m_hoverNode.reset();
	m_hoverSegment.reset();
	m_hoverCurveHandle = false;
	m_hoverCurve = false;

	m_previewOverrideModel.clear();
	reconnectWatchedClip();
	reconnectPreviewModel();
	update();
}


void InlineAutomationOverlay::reconnectWatchedClip()
{
	AutomationClip* next = activeClip();
	if (m_watchedClip == next) { return; }

	if (m_watchedClip)
	{
		disconnect(m_watchedClip, nullptr, this, nullptr);
	}
	m_watchedClip = next;
	if (m_watchedClip)
	{
		connect(m_watchedClip, &AutomationClip::dataChanged, this, qOverload<>(&QWidget::update));
		connect(m_watchedClip, &Clip::destroyedClip, this, [this]() {
			if (m_dragClip == m_watchedClip)
			{
				hideNodeReadout();
				m_dragMode = DragMode::None;
				m_dragNode.reset();
				m_dragClip.clear();
				m_moveOrigTimeMap.clear();
			}
			m_hoverNode.reset();
			m_hoverSegment.reset();
			m_watchedClip.clear();
			update();
		});
	}
}


void InlineAutomationOverlay::reconnectPreviewModel()
{
	AutomatableModel* next = activeClip() ? nullptr : displayedModel();
	if (m_watchedPreviewModel == next) { return; }

	if (m_watchedPreviewModel)
	{
		disconnect(m_watchedPreviewModel, nullptr, this, nullptr);
	}
	m_watchedPreviewModel = next;
	if (m_watchedPreviewModel)
	{
		connect(m_watchedPreviewModel, &Model::dataChanged, this, qOverload<>(&QWidget::update));
	}
}


float InlineAutomationOverlay::pixelsPerTick() const
{
	const float ppb = m_trackView ? m_trackView->trackContainerView()->pixelsPerBar() : 128.f;
	return ppb / static_cast<float>(TimePos::ticksPerBar());
}


float InlineAutomationOverlay::xOfTick(int tick) const
{
	const int beginTick = m_trackView ? m_trackView->trackContainerView()->currentPosition().getTicks() : 0;
	return (tick - beginTick) * pixelsPerTick();
}


int InlineAutomationOverlay::tickAtX(float x) const
{
	const int beginTick = m_trackView ? m_trackView->trackContainerView()->currentPosition().getTicks() : 0;
	const float ppt = pixelsPerTick();
	if (ppt <= 0.f) { return std::max(0, beginTick); }
	return std::max(0, beginTick + static_cast<int>(std::lround(x / ppt)));
}


float InlineAutomationOverlay::yOfValue(float value) const
{
	const AutomatableModel* model = activeClip() ? activeClip()->firstObject() : displayedModel();
	if (!model) { return height() / 2.f; }
	const float min = model->minValue<float>();
	const float max = model->maxValue<float>();
	if (max <= min) { return height() / 2.f; }
	const float span = std::max(1.f, static_cast<float>(height() - 2 * VerticalMargin));
	return VerticalMargin + (max - value) * span / (max - min);
}


float InlineAutomationOverlay::valueAtY(float y) const
{
	const AutomatableModel* model = activeClip() ? activeClip()->firstObject() : displayedModel();
	if (!model) { return 0.f; }
	const float min = model->minValue<float>();
	const float max = model->maxValue<float>();
	const float span = std::max(1.f, static_cast<float>(height() - 2 * VerticalMargin));
	const float raw = max - (y - VerticalMargin) / span * (max - min);
	return snapValue(raw, model);
}


float InlineAutomationOverlay::snapValue(float value, const AutomatableModel* model) const
{
	return snapModelValue(value, model);
}


int InlineAutomationOverlay::snapStepTicks() const
{
	float snapBars = 1.f / 4.f;
	if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor)
	{
		snapBars = gui->songEditor()->m_editor->getSnapSize();
	}
	return std::max(1, static_cast<int>(std::lround(snapBars * TimePos::ticksPerBar())));
}


int InlineAutomationOverlay::quantizeTick(int tick, bool unquantized) const
{
	tick = std::max(0, tick);
	if (unquantized) { return tick; }
	const int stepTicks = snapStepTicks();
	return std::max(0, static_cast<int>(std::lround(static_cast<double>(tick) / stepTicks)) * stepTicks);
}


std::optional<int> InlineAutomationOverlay::nodeAt(const QPoint& pos) const
{
	const AutomationClip* clip = activeClip();
	if (!clip || !clip->hasAutomation()) { return std::nullopt; }

	const auto& timeMap = clip->getTimeMap();
	std::optional<int> nearest;
	float nearestDistSq = static_cast<float>(NodeHitRadius * NodeHitRadius + 1);

	const int minTick = std::max(0, tickAtX(pos.x() - NodeHitRadius));
	for (auto it = timeMap.lowerBound(minTick); it != timeMap.end(); ++it)
	{
		const float dx = xOfTick(POS(it)) - pos.x();
		if (dx > NodeHitRadius) { break; }
		const float dy = yOfValue(INVAL(it)) - pos.y();
		const float distSq = dx * dx + dy * dy;
		if (distSq < nearestDistSq)
		{
			nearestDistSq = distSq;
			nearest = POS(it);
		}
	}
	return nearest;
}


std::optional<InlineAutomationOverlay::SegmentInfo> InlineAutomationOverlay::segmentAt(
	const QPoint& pos, bool requireNearCurve) const
{
	const AutomationClip* clip = activeClip();
	if (!clip || !clip->hasAutomation()) { return std::nullopt; }

	const auto& tm = clip->getTimeMap();
	if (tm.size() < 2) { return std::nullopt; }

	const int tick = tickAtX(pos.x());
	auto nit = tm.upperBound(tick);
	if (nit == tm.begin() || nit == tm.end()) { return std::nullopt; }
	auto it = std::prev(nit);

	const float x1 = xOfTick(POS(it));
	const float x2 = xOfTick(POS(nit));
	if (x2 - x1 < 16.f) { return std::nullopt; }
	if (pos.x() < x1 + 4.f || pos.x() > x2 - 4.f) { return std::nullopt; }

	if (requireNearCurve && !isOnCurve(pos))
	{
		return std::nullopt;
	}

	const int tickSpan = POS(nit) - POS(it);
	const int midTick = POS(it) + tickSpan / 2;
	const float midVal = (tickSpan >= 2) ? clip->valueAt(TimePos(midTick)) : (0.5f * (OUTVAL(it) + INVAL(nit)));
	const float range = std::max(1e-5f, clip->getMax() - clip->getMin());
	const bool isLinearProg = clip->progressionType() == AutomationClip::ProgressionType::Linear;
	const bool nonFlat = std::abs(OUTVAL(it) - INVAL(nit)) > 1e-4f * range;

	SegmentInfo info;
	info.startTick = POS(it);
	info.endTick = POS(nit);
	info.handlePos = QPointF(xOfTick(midTick), yOfValue(midVal));
	info.currentCurve = CURVE(it);
	info.bendable = isLinearProg && nonFlat && tickSpan >= 2;
	return info;
}


bool InlineAutomationOverlay::isOnCurveHandle(const QPoint& pos, const SegmentInfo& seg) const
{
	if (!seg.bendable) { return false; }
	const float dx = static_cast<float>(pos.x()) - static_cast<float>(seg.handlePos.x());
	const float dy = static_cast<float>(pos.y()) - static_cast<float>(seg.handlePos.y());
	return (dx * dx + dy * dy) <= static_cast<float>(CurveHandleHitRadius * CurveHandleHitRadius);
}


bool InlineAutomationOverlay::isOnCurve(const QPoint& pos) const
{
	const AutomationClip* clip = activeClip();
	if (clip && clip->hasAutomation())
	{
		const auto& tm = clip->getTimeMap();
		float top = static_cast<float>(height());
		float bottom = 0.f;
		for (int dx = -2; dx <= 2; ++dx)
		{
			const int tick = tickAtX(pos.x() + dx);
			const float val = (tick < POS(tm.begin())) ? INVAL(tm.begin()) : clip->valueAt(TimePos(tick));
			const float y = yOfValue(val);
			top = std::min(top, y);
			bottom = std::max(bottom, y);
		}
		return pos.y() >= top - CurveHitDistance && pos.y() <= bottom + CurveHitDistance;
	}
	if (const AutomatableModel* model = displayedModel())
	{
		const float y = yOfValue(model->inverseScaledValue(model->value<float>()));
		return std::abs(pos.y() - y) <= CurveHitDistance;
	}
	return false;
}


bool InlineAutomationOverlay::isInSelectionBand(const QPoint& pos) const
{
	if (!hasTimeSelection()) { return false; }
	const float x1 = xOfTick(m_selStartTick);
	const float x2 = xOfTick(m_selEndTick);
	return pos.x() >= x1 && pos.x() <= x2;
}


InlineAutomationOverlay::HudLayout InlineAutomationOverlay::computeHudLayout() const
{
	HudLayout layout;
	if (width() < 60 || height() < 16) { return layout; }

	const bool compact = height() <= 36;
	const int pillH = compact ? 13 : 16;
	const int pillLeft = 8; // Clears tick-0 nodes at x=0 (radius 3.5..5px)
	const int marginY = compact ? 1 : 2;

	QFont f = font();
	f.setPixelSize(compact ? 9 : 10);
	QFontMetrics fm(f);

	const Track* t = track();
	const auto list = t ? t->inlineAutomations() : std::vector<AutomationClip*>{};
	const AutomationClip* active = activeClip();
	const AutomatableModel* model = displayedModel();

	QString text;
	if (active)
	{
		int idx = 0;
		for (int i = 0; i < static_cast<int>(list.size()); ++i)
		{
			if (list[i] == active) { idx = i + 1; break; }
		}
		text = labelForClip(active);
		if (list.size() > 1)
		{
			text += QStringLiteral(" (%1/%2)").arg(idx).arg(list.size());
		}
		if (active->isMuted())
		{
			text += tr(" [M]");
		}
	}
	else if (model)
	{
		text = model->displayName().trimmed();
		if (text.isEmpty()) { text = tr("Automation"); }
	}
	else
	{
		text = tr("Automate…");
	}

	const int maxTextW = std::clamp(width() - 95, 42, 165);
	const int textW = std::min(fm.horizontalAdvance(text), maxTextW);
	const int paramW = textW + (compact ? 22 : 25);
	const int navW = (list.size() >= 2) ? (compact ? 14 : 16) : 0;
	const int addW = compact ? 15 : 17;
	const int drawW = compact ? 15 : 17;
	const int pillW = paramW + navW * 2 + addW + drawW;

	const int yTop = marginY;
	const int yBottom = std::max(yTop, height() - pillH - marginY);
	const int yMid = (height() - pillH) / 2;
	const bool hasMidSlot = (height() >= pillH * 2 + 12) && (yMid > yTop + 2) && (yMid < yBottom - 2);

	constexpr float OccludeMargin = NodeHoverRadius + 1.5f;
	constexpr float NearMargin = NodeHoverRadius + 5.0f;
	constexpr int MaxLocalNudgePx = 200;

	struct NodePt
	{
		float x;
		float y;
		bool active;
	};
	std::vector<NodePt> nodes;
	if (active && active->hasAutomation())
	{
		const auto& tm = active->getTimeMap();
		const int minTick = std::max(0, tickAtX(static_cast<float>(pillLeft) - NearMargin - 2.f));
		const float maxScanX = static_cast<float>(std::min(width(), pillLeft + MaxLocalNudgePx + pillW + 16));
		for (auto it = tm.lowerBound(minTick); it != tm.end(); ++it)
		{
			const float nx = xOfTick(POS(it));
			if (nx > maxScanX) { break; }
			const bool isActive = (m_dragNode && POS(it) == *m_dragNode)
				|| (m_dragMode == DragMode::PencilDraw && POS(it) == m_lastPencilTick)
				|| (m_hoverNode && POS(it) == *m_hoverNode);
			nodes.push_back({nx, yOfValue(INVAL(it)), isActive});
			if (std::abs(OFFSET(it)) > 1e-5f)
			{
				nodes.push_back({nx, yOfValue(OUTVAL(it)), isActive});
			}
		}
	}

	std::optional<QPointF> handlePt;
	if (m_dragMode == DragMode::CurveBend && active && active->hasAutomation() && m_bendEndTick - m_bendStartTick >= 2)
	{
		const int midTick = m_bendStartTick + (m_bendEndTick - m_bendStartTick) / 2;
		handlePt = QPointF(xOfTick(midTick), yOfValue(active->valueAt(TimePos(midTick))));
	}
	else if (m_hoverSegment && m_hoverSegment->bendable)
	{
		handlePt = m_hoverSegment->handlePos;
	}

	struct PlacementScore
	{
		int occluded = 0;
		int cost = 0;
	};

	auto scorePlacement = [&](int candX, int candY) -> PlacementScore {
		PlacementScore res;
		const QRectF r(candX, candY, pillW, pillH);

		for (const auto& np : nodes)
		{
			const float dx = (np.x < r.left()) ? static_cast<float>(r.left() - np.x)
				: ((np.x > r.right()) ? static_cast<float>(np.x - r.right()) : 0.f);
			const float dy = (np.y < r.top()) ? static_cast<float>(r.top() - np.y)
				: ((np.y > r.bottom()) ? static_cast<float>(np.y - r.bottom()) : 0.f);
			const float dist = std::hypot(dx, dy);
			if (dist <= OccludeMargin)
			{
				++res.occluded;
				res.cost += (np.active ? 50000 : 10000) + static_cast<int>((OccludeMargin - dist) * 10.f);
			}
			else if (dist <= NearMargin)
			{
				res.cost += np.active ? 200 : 40;
			}
		}

		if (handlePt)
		{
			const float hx = static_cast<float>(handlePt->x());
			const float hy = static_cast<float>(handlePt->y());
			const float dx = (hx < r.left()) ? static_cast<float>(r.left() - hx)
				: ((hx > r.right()) ? static_cast<float>(hx - r.right()) : 0.f);
			const float dy = (hy < r.top()) ? static_cast<float>(r.top() - hy)
				: ((hy > r.bottom()) ? static_cast<float>(hy - r.bottom()) : 0.f);
			if (std::hypot(dx, dy) <= 7.0f)
			{
				res.cost += 4000;
			}
		}

		if (active && active->hasAutomation())
		{
			constexpr int Samples = 17;
			for (int i = 0; i < Samples; ++i)
			{
				const float sx = static_cast<float>(candX) + (pillW * static_cast<float>(i)) / (Samples - 1);
				const int sTick = tickAtX(sx);
				const float sVal = evalClipValueHoldingFirst(active, sTick);
				const float sy = yOfValue(sVal);
				if (sy >= r.top() - 1.5 && sy <= r.bottom() + 1.5)
				{
					res.cost += 20;
				}
			}
		}
		else if (model)
		{
			const float previewY = yOfValue(model->inverseScaledValue(model->value<float>()));
			if (previewY >= r.top() - 1.5 && previewY <= r.bottom() + 1.5)
			{
				res.cost += 100;
			}
		}

		if (candY == yTop) { /* preferred */ }
		else if (candY == yBottom) { res.cost += 1; }
		else if (hasMidSlot && candY == yMid) { res.cost += 2; }
		else { res.cost += 15; }

		return res;
	};

	// Pass 1: Dodge strictly vertically on the left edge (top, bottom, middle, intermediate gaps on tall tracks)
	std::vector<int> yCandidates;
	yCandidates.push_back(yTop);
	if (yBottom > yTop) { yCandidates.push_back(yBottom); }
	if (hasMidSlot) { yCandidates.push_back(yMid); }
	if (height() >= pillH * 2 + 20)
	{
		for (int cy = yTop + 4; cy <= yBottom - 4; cy += 4)
		{
			if (std::find(yCandidates.begin(), yCandidates.end(), cy) == yCandidates.end())
			{
				yCandidates.push_back(cy);
			}
		}
	}

	int bestX = pillLeft;
	int bestY = yTop;
	PlacementScore bestScore = scorePlacement(pillLeft, yTop);
	if (bestScore.cost > 0)
	{
		for (std::size_t i = 1; i < yCandidates.size(); ++i)
		{
			const PlacementScore sc = scorePlacement(pillLeft, yCandidates[i]);
			if (sc.cost < bestScore.cost)
			{
				bestScore = sc;
				bestY = yCandidates[i];
			}
		}
	}

	// Pass 2: Only if EVERY vertical slot on the left edge directly occludes a point,
	// nudge locally just past the blocking point(s) while staying near the left edge (never far right).
	if (bestScore.occluded > 0)
	{
		const int maxX = std::min(width() - pillW - 6, pillLeft + MaxLocalNudgePx);
		if (maxX > pillLeft)
		{
			std::vector<int> xCandidates;
			for (const auto& np : nodes)
			{
				const int after = static_cast<int>(std::ceil(np.x + OccludeMargin + 2.f));
				if (after > pillLeft && after <= maxX)
				{
					xCandidates.push_back(after);
				}
			}
			for (int step : {48, 96, 144, MaxLocalNudgePx})
			{
				const int cx = std::min(pillLeft + step, maxX);
				if (cx > pillLeft)
				{
					xCandidates.push_back(cx);
				}
			}
			std::sort(xCandidates.begin(), xCandidates.end());
			xCandidates.erase(std::unique(xCandidates.begin(), xCandidates.end()), xCandidates.end());

			std::vector<int> anchorYs;
			anchorYs.push_back(yTop);
			if (yBottom > yTop) { anchorYs.push_back(yBottom); }
			if (hasMidSlot) { anchorYs.push_back(yMid); }

			for (int cx : xCandidates)
			{
				for (int cy : anchorYs)
				{
					PlacementScore sc = scorePlacement(cx, cy);
					sc.cost += (cx - pillLeft) / 2;
					if (sc.cost < bestScore.cost)
					{
						bestScore = sc;
						bestX = cx;
						bestY = cy;
					}
				}
			}
		}
	}

	int x = bestX;
	const int y = bestY;
	layout.paramRect = QRect(x, y, paramW, pillH);
	x += paramW;

	if (navW > 0)
	{
		layout.prevRect = QRect(x, y, navW, pillH);
		x += navW;
		layout.nextRect = QRect(x, y, navW, pillH);
		x += navW;
	}

	layout.addRect = QRect(x, y, addW, pillH);
	x += addW;

	layout.drawRect = QRect(x, y, drawW, pillH);
	x += drawW;

	layout.container = QRect(bestX, y, x - bestX, pillH);
	return layout;
}


InlineAutomationOverlay::HudHit InlineAutomationOverlay::hudHitAt(const QPoint& pos) const
{
	const HudLayout hud = computeHudLayout();
	if (!hud.container.contains(pos)) { return HudHit::None; }
	if (hud.paramRect.contains(pos)) { return HudHit::ParamButton; }
	if (hud.prevRect.isValid() && hud.prevRect.contains(pos)) { return HudHit::PrevButton; }
	if (hud.nextRect.isValid() && hud.nextRect.contains(pos)) { return HudHit::NextButton; }
	if (hud.addRect.contains(pos)) { return HudHit::AddButton; }
	if (hud.drawRect.isValid() && hud.drawRect.contains(pos)) { return HudHit::DrawButton; }
	return HudHit::None;
}


void InlineAutomationOverlay::updateHover(const QPoint& pos, Qt::KeyboardModifiers mods)
{
	const HudHit hud = rect().contains(pos) ? hudHitAt(pos) : HudHit::None;
	std::optional<int> node;
	std::optional<SegmentInfo> seg;
	bool onHandle = false;
	bool curve = false;
	bool inSel = false;

	if (hud == HudHit::None && rect().contains(pos))
	{
		if (!isDrawMode())
		{
			node = nodeAt(pos);
			if (!node)
			{
				seg = segmentAt(pos, false);
				if (seg)
				{
					onHandle = isOnCurveHandle(pos, *seg);
				}
				const bool inSelBand = isInSelectionBand(pos);
				const bool prioritySel = inSelBand && (pos.y() <= 8 || ((mods & Qt::AltModifier) != 0));
				curve = !onHandle && !prioritySel && isOnCurve(pos);
				inSel = !onHandle && (prioritySel || (!curve && inSelBand));
			}
		}
	}

	const bool segChanged = (seg.has_value() != m_hoverSegment.has_value())
		|| (seg && m_hoverSegment && (seg->startTick != m_hoverSegment->startTick || seg->endTick != m_hoverSegment->endTick));
	if (hud != m_hoverHud || node != m_hoverNode || segChanged
		|| onHandle != m_hoverCurveHandle || curve != m_hoverCurve || inSel != m_hoverSelection)
	{
		m_hoverHud = hud;
		m_hoverNode = node;
		m_hoverSegment = seg;
		m_hoverCurveHandle = onHandle;
		m_hoverCurve = curve;
		m_hoverSelection = inSel;
		update();
	}

	const bool altHeld = (mods & Qt::AltModifier) != 0;
	const bool ctrlHeld = (mods & Qt::ControlModifier) != 0;

	if (hud != HudHit::None) { setCursor(Qt::PointingHandCursor); }
	else if (isDrawMode()) { setCursor(Qt::CrossCursor); }
	else if (node) { setCursor(Qt::OpenHandCursor); }
	else if (onHandle || (altHeld && seg && seg->bendable)) { setCursor(Qt::SizeVerCursor); }
	else if (ctrlHeld && seg) { setCursor(Qt::SizeVerCursor); }
	else if (inSel) { setCursor(Qt::SizeHorCursor); }
	else { setCursor(Qt::CrossCursor); }
}


void InlineAutomationOverlay::showNodeReadout(AutomationClip* clip, int tick, bool showOutValue)
{
	if (!clip) { return; }
	const auto it = clip->getTimeMap().constFind(tick);
	if (it == clip->getTimeMap().constEnd()) { return; }

	if (!s_readoutFloat)
	{
		s_readoutFloat = new TextFloat;
		s_readoutFloat->setPixmap(embed::getIconPixmap("automation"));
	}

	const AutomatableModel* model = clip->firstObject();
	const TimePos pos(tick);
	const float shownVal = showOutValue ? OUTVAL(it) : INVAL(it);
	s_readoutFloat->setTitle(labelForClip(clip));
	s_readoutFloat->setText(tr("%1 at %2:%3")
		.arg(model->displayValue(shownVal))
		.arg(pos.getBar() + 1)
		.arg(pos.getTicks() % TimePos::ticksPerBar()));
	const int anchorX = std::clamp(static_cast<int>(xOfTick(tick)) + 14, 4, std::max(4, width() - 120));
	s_readoutFloat->moveGlobal(this, QPoint(anchorX, height() + 4));
	s_readoutFloat->show();
}


void InlineAutomationOverlay::showCurveReadout(AutomationClip* clip, float curve, const QPoint& anchor)
{
	if (!clip) { return; }
	if (!s_readoutFloat)
	{
		s_readoutFloat = new TextFloat;
		s_readoutFloat->setPixmap(embed::getIconPixmap("automation"));
	}

	const int pct = static_cast<int>(std::lround(curve * 100.f));
	QString desc;
	if (pct == 0) { desc = tr("Linear (0%)"); }
	else if (pct > 0) { desc = tr("Curve: +%1% (Convex)").arg(pct); }
	else { desc = tr("Curve: %1% (Concave)").arg(pct); }

	s_readoutFloat->setTitle(labelForClip(clip));
	s_readoutFloat->setText(desc);
	const int anchorX = std::clamp(anchor.x() + 14, 4, std::max(4, width() - 140));
	s_readoutFloat->moveGlobal(this, QPoint(anchorX, height() + 4));
	s_readoutFloat->show();
}


void InlineAutomationOverlay::showRangeReadout(
	const QString& title, int startTick, int endTick, const QPoint& anchor)
{
	if (!s_readoutFloat)
	{
		s_readoutFloat = new TextFloat;
		s_readoutFloat->setPixmap(embed::getIconPixmap("automation"));
	}
	const TimePos s(startTick);
	const TimePos e(endTick);
	s_readoutFloat->setTitle(title);
	s_readoutFloat->setText(tr("%1:%2 – %3:%4")
		.arg(s.getBar() + 1).arg(s.getTicks() % TimePos::ticksPerBar())
		.arg(e.getBar() + 1).arg(e.getTicks() % TimePos::ticksPerBar()));
	const int anchorX = std::clamp(anchor.x() + 14, 4, std::max(4, width() - 140));
	s_readoutFloat->moveGlobal(this, QPoint(anchorX, height() + 4));
	s_readoutFloat->show();
}


void InlineAutomationOverlay::hideNodeReadout()
{
	if (s_readoutFloat)
	{
		s_readoutFloat->hide();
	}
}


void InlineAutomationOverlay::openParamPicker()
{
	QPointer<Track> t(track());
	QPointer<InlineAutomationOverlay> self(this);
	if (!t) { return; }
	TrackAutomationDialog dialog(t, window());
	dialog.setWindowTitle(tr("Automation — %1").arg(t->name()));
	if (dialog.exec() == QDialog::Accepted && dialog.selectedModel() && t)
	{
		if (self) { self->m_previewOverrideModel.clear(); }
		showInlineAutomationForModel(dialog.selectedModel(), t);
	}
}


void InlineAutomationOverlay::openHudMenu()
{
	QMenu menu(this);
	const int startTick = hasTimeSelection() ? m_selStartTick : -1;
	const int lenTicks = hasTimeSelection() ? (m_selEndTick - m_selStartTick) : -1;
	populateInlineAutomationMenu(&menu, m_trackView, startTick, lenTicks);
	const HudLayout hud = computeHudLayout();
	menu.exec(mapToGlobal(QPoint(hud.paramRect.left(), hud.paramRect.bottom() + 2)));
}


void InlineAutomationOverlay::applyPencilPoint(
	AutomationClip* clip, int tick, float value, bool unquantized, bool stepped)
{
	if (!clip) { return; }
	tick = std::max(0, tick);
	const int stepTicks = snapStepTicks();

	if (stepped)
	{
		const int cellStart = (tick / stepTicks) * stepTicks;
		const int cellEnd = cellStart + stepTicks;
		float prevVal = value;
		if (const auto& tm = clip->getTimeMap(); !tm.isEmpty())
		{
			if (POS(tm.begin()) <= cellStart)
			{
				prevVal = evalClipValueHoldingFirst(clip, cellStart);
			}
		}
		if (cellStart + 1 <= cellEnd - 1)
		{
			clip->removeNodes(cellStart + 1, cellEnd - 1);
		}
		clip->putValues(TimePos(cellStart), prevVal, value, false, true);
		if (const auto nextIt = clip->getTimeMap().constFind(cellEnd); nextIt != clip->getTimeMap().constEnd())
		{
			const float nextOut = OUTVAL(nextIt);
			const float nextCurve = CURVE(nextIt);
			clip->putValues(TimePos(cellEnd), value, nextOut, false, true);
			if (std::abs(nextCurve) > 1e-5f)
			{
				clip->setSegmentCurve(TimePos(cellEnd), nextCurve);
			}
		}
		else
		{
			clip->putValue(TimePos(cellEnd), value, false, true);
		}
		m_lastPencilTick = cellStart;
		m_lastPencilValue = value;
		return;
	}

	const int targetTick = quantizeTick(tick, unquantized);
	if (m_lastPencilTick >= 0 && std::abs(targetTick - m_lastPencilTick) > 1)
	{
		const int lo = std::min(m_lastPencilTick, targetTick) + 1;
		const int hi = std::max(m_lastPencilTick, targetTick) - 1;
		if (lo <= hi)
		{
			clip->removeNodes(lo, hi);
		}
	}
	clip->putValue(TimePos(targetTick), value, false, true);
	m_lastPencilTick = targetTick;
	m_lastPencilValue = value;
}


void InlineAutomationOverlay::keyPressEvent(QKeyEvent* ke)
{
	const bool ctrl = (ke->modifiers() & Qt::ControlModifier) != 0;

	if (ctrl && ke->key() == Qt::Key_C && hasTimeSelection())
	{
		if (copySelection()) { ke->accept(); return; }
	}
	else if (ctrl && ke->key() == Qt::Key_X && hasTimeSelection())
	{
		if (copySelection()) { deleteSelection(); ke->accept(); return; }
	}
	else if (ctrl && ke->key() == Qt::Key_V && hasCopiedPattern())
	{
		const int pasteTick = hasTimeSelection()
			? m_selStartTick
			: (m_trackView ? m_trackView->trackContainerView()->currentPosition().getTicks() : 0);
		if (pasteAt(pasteTick)) { ke->accept(); return; }
	}
	else if (ctrl && ke->key() == Qt::Key_D && hasTimeSelection())
	{
		if (duplicateSelection()) { ke->accept(); return; }
	}
	else if ((ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) && hasTimeSelection())
	{
		if (deleteSelection()) { ke->accept(); return; }
	}
	else if (ke->key() == Qt::Key_Escape && hasTimeSelection())
	{
		clearTimeSelection();
		ke->accept();
		return;
	}

	QWidget::keyPressEvent(ke);
}


void InlineAutomationOverlay::mousePressEvent(QMouseEvent* me)
{
	setFocus(Qt::MouseFocusReason);
	m_skipContextMenu = false;
	const QPoint pos = position(me);

	if (me->button() == Qt::LeftButton)
	{
		const HudHit hud = hudHitAt(pos);
		if (hud != HudHit::None)
		{
			if (hud == HudHit::ParamButton)
			{
				openHudMenu();
			}
			else if (hud == HudHit::PrevButton)
			{
				cycleDisplayedParameter(-1);
			}
			else if (hud == HudHit::NextButton)
			{
				cycleDisplayedParameter(1);
			}
			else if (hud == HudHit::AddButton)
			{
				openParamPicker();
			}
			else if (hud == HudHit::DrawButton)
			{
				if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor)
				{
					gui->songEditor()->m_editor->toggleAutomationDrawMode();
				}
			}
			me->accept();
			return;
		}

		// 1. Pencil / Freehand Draw Mode (B)
		if (isDrawMode())
		{
			clearTimeSelection();
			AutomationClip* clip = activeClip();
			if (!clip)
			{
				if (AutomatableModel* preview = displayedModel(); preview && track())
				{
					m_previewOverrideModel.clear();
					clip = track()->ensureInlineAutomation(preview);
				}
				else
				{
					openParamPicker();
					me->accept();
					return;
				}
			}
			if (!clip) { return; }

			clip->addJournalCheckPoint();
			m_dragMode = DragMode::PencilDraw;
			m_dragClip = clip;
			m_lastPencilTick = -1;
			const bool unquantized = (me->modifiers() & Qt::AltModifier) != 0;
			const bool stepped = (me->modifiers() & Qt::ShiftModifier) != 0;
			applyPencilPoint(clip, tickAtX(pos.x()), valueAtY(pos.y()), unquantized, stepped);
			if (Engine::getSong()) { Engine::getSong()->setModified(); }
			showNodeReadout(clip, m_lastPencilTick, stepped);
			update();
			me->accept();
			return;
		}

		const auto existingNode = nodeAt(pos);
		// A plain struct plus flag rather than std::optional: GCC falsely warns its fields may be used uninitialized
		SegmentInfo segInfo;
		bool hasSeg = false;
		if (!existingNode)
		{
			if (const auto found = segmentAt(pos, false))
			{
				segInfo = *found;
				hasSeg = true;
			}
		}
		const bool hitHandle = hasSeg && isOnCurveHandle(pos, segInfo);
		const bool inSelBand = isInSelectionBand(pos);
		const bool prioritySel = inSelBand && (pos.y() <= 8 || ((me->modifiers() & Qt::AltModifier) != 0));
		const bool onCurve = !existingNode && !hitHandle && !prioritySel && isOnCurve(pos);
		const bool inSel = !existingNode && !hitHandle && (prioritySel || (!onCurve && inSelBand));
		const bool altBend = !existingNode && !inSel && (me->modifiers() & Qt::AltModifier) && hasSeg && segInfo.bendable;
		const bool ctrlSegShift = !existingNode && !hitHandle && (me->modifiers() & Qt::ControlModifier) && hasSeg;

		// 2. Per-segment curve bending (drag midpoint diamond handle OR Alt+drag segment)
		if (hitHandle || altBend)
		{
			if (AutomationClip* clip = activeClip())
			{
				clip->addJournalCheckPoint();
				m_dragMode = DragMode::CurveBend;
				m_dragClip = clip;
				m_bendStartTick = segInfo.startTick;
				m_bendEndTick = segInfo.endTick;
				m_bendStartCurve = segInfo.currentCurve;
				m_bendStartY = static_cast<float>(pos.y());
				m_fineModeActive = (me->modifiers() & Qt::ShiftModifier) != 0;
				setCursor(Qt::SizeVerCursor);
				showCurveReadout(clip, m_bendStartCurve, pos);
				update();
				me->accept();
				return;
			}
		}

		// 3. Ctrl/Cmd + drag segment vertically shifts both endpoints together
		if (ctrlSegShift)
		{
			if (AutomationClip* clip = activeClip())
			{
				const auto& tm = clip->getTimeMap();
				const auto sIt = tm.constFind(segInfo.startTick);
				const auto eIt = tm.constFind(segInfo.endTick);
				if (sIt != tm.constEnd() && eIt != tm.constEnd())
				{
					clip->addJournalCheckPoint();
					m_dragMode = DragMode::SegmentShift;
					m_dragClip = clip;
					m_segStartTick = segInfo.startTick;
					m_segEndTick = segInfo.endTick;
					m_segStartY = static_cast<float>(pos.y());
					m_segOrigStartIn = INVAL(sIt);
					m_segOrigStartOut = OUTVAL(sIt);
					m_segOrigEndIn = INVAL(eIt);
					m_segOrigEndOut = OUTVAL(eIt);
					m_fineModeActive = (me->modifiers() & Qt::ShiftModifier) != 0;
					setCursor(Qt::SizeVerCursor);
					update();
					me->accept();
					return;
				}
			}
		}

		// 4. Drag inside an existing time-range selection -> move (or Alt+drag copy) the entire pattern!
		if (inSel)
		{
			if (AutomationClip* clip = activeClip(); clip && clip->hasAutomation())
			{
				clip->addJournalCheckPoint();
				m_dragMode = DragMode::RangeMove;
				m_dragClip = clip;
				m_moveOrigStartTick = m_selStartTick;
				m_moveOrigEndTick = m_selEndTick;
				m_moveGrabTick = tickAtX(pos.x());
				m_moveCopyMode = (me->modifiers() & Qt::AltModifier) != 0;
				m_moveOrigTimeMap = clip->getTimeMap();
				m_movePattern = capturePatternFromClip(clip, m_selStartTick, m_selEndTick);
				setCursor(Qt::ClosedHandCursor);
				showRangeReadout(
					m_moveCopyMode ? tr("Copy pattern") : tr("Move pattern"),
					m_selStartTick, m_selEndTick, pos);
				update();
				me->accept();
				return;
			}
		}

		// Shift+Left click off a breakpoint passes through to TrackView for vertical track resizing
		if (!existingNode && (me->modifiers() & Qt::ShiftModifier))
		{
			me->ignore();
			return;
		}

		// 5. Clicking directly on a breakpoint OR directly on the curve line -> grab / add & drag breakpoint immediately
		if (existingNode || onCurve)
		{
			clearTimeSelection();
			AutomationClip* clip = activeClip();
			if (!clip)
			{
				if (AutomatableModel* preview = displayedModel(); preview && track())
				{
					m_previewOverrideModel.clear();
					clip = track()->ensureInlineAutomation(preview);
				}
				else
				{
					openParamPicker();
					me->accept();
					return;
				}
			}
			if (!clip) { return; }

			clip->addJournalCheckPoint();
			const bool unquantized = (me->modifiers() & Qt::AltModifier) != 0;
			int tick = quantizeTick(tickAtX(pos.x()), unquantized);
			float value = valueAtY(pos.y());
			m_dragOffset = QPoint();

			if (existingNode)
			{
				tick = *existingNode;
				if (const auto it = clip->getTimeMap().constFind(tick); it != clip->getTimeMap().constEnd())
				{
					value = INVAL(it);
					m_dragOffset = pos - QPointF(xOfTick(tick), yOfValue(value)).toPoint();
				}
			}

			m_dragMode = DragMode::Node;
			m_dragClip = clip;
			m_fineModeActive = false;
			m_fineAnchorValue = value;
			m_fineAnchorY = static_cast<float>(pos.y());
			m_dragNode = clip->setDragValue(TimePos(tick), value, false, true);

			if (Engine::getSong()) { Engine::getSong()->setModified(); }
			setCursor(Qt::ClosedHandCursor);
			showNodeReadout(clip, *m_dragNode);
			update();
			me->accept();
			return;
		}

		// 6. Clicking empty space away from curve/nodes:
		//    - Dragging horizontally >= 6px highlights a time selection (for Move / Copy / Duplicate / Insert Shape)
		//    - Releasing without dragging drops a breakpoint right at the click (or clears an active selection)
		m_dragMode = DragMode::PendingClickOrSelect;
		m_pendingPressPos = pos;
		m_pendingUnquantized = (me->modifiers() & Qt::AltModifier) != 0;
		m_pendingPressTick = quantizeTick(tickAtX(pos.x()), m_pendingUnquantized);
		m_hadSelectionOnPress = hasTimeSelection();
		me->accept();
		return;
	}

	if (me->button() == Qt::RightButton)
	{
		if (m_dragMode != DragMode::None)
		{
			me->accept();
			return;
		}
		if (hudHitAt(pos) == HudHit::None)
		{
			if (const auto node = nodeAt(pos))
			{
				if (AutomationClip* clip = activeClip())
				{
					clip->addJournalCheckPoint();
					clip->removeNode(TimePos(*node));
					if (Engine::getSong()) { Engine::getSong()->setModified(); }
					m_skipContextMenu = true;
					updateHover(pos, me->modifiers());
					update();
					me->accept();
					return;
				}
			}

			if (const auto seg = segmentAt(pos, false); seg && seg->bendable)
			{
				if (isOnCurveHandle(pos, *seg) || (me->modifiers() & Qt::AltModifier))
				{
					if (AutomationClip* clip = activeClip())
					{
						clip->addJournalCheckPoint();
						clip->setSegmentCurve(TimePos(seg->startTick), 0.0f);
						if (Engine::getSong()) { Engine::getSong()->setModified(); }
						m_skipContextMenu = true;
						updateHover(pos, me->modifiers());
						update();
						me->accept();
						return;
					}
				}
			}
		}
	}

	QWidget::mousePressEvent(me);
}


void InlineAutomationOverlay::mouseMoveEvent(QMouseEvent* me)
{
	const QPoint pos = position(me);

	if (m_dragMode == DragMode::PendingClickOrSelect)
	{
		if (std::abs(pos.x() - m_pendingPressPos.x()) >= RangeSelectDragThresholdPx)
		{
			m_dragMode = DragMode::RangeSelect;
			m_rangeAnchorTick = m_pendingPressTick;
			const bool unquantized = (me->modifiers() & Qt::AltModifier) != 0;
			const int curTick = quantizeTick(tickAtX(pos.x()), unquantized);
			setTimeSelection(m_rangeAnchorTick, curTick);
			if (hasTimeSelection())
			{
				showRangeReadout(tr("Select range"), m_selStartTick, m_selEndTick, pos);
			}
		}
		me->accept();
		return;
	}

	if (m_dragMode == DragMode::RangeSelect)
	{
		const bool unquantized = (me->modifiers() & Qt::AltModifier) != 0;
		const int curTick = quantizeTick(tickAtX(pos.x()), unquantized);
		setTimeSelection(m_rangeAnchorTick, curTick);
		if (hasTimeSelection())
		{
			showRangeReadout(tr("Select range"), m_selStartTick, m_selEndTick, pos);
		}
		else
		{
			hideNodeReadout();
		}
		me->accept();
		return;
	}

	if (m_dragMode == DragMode::RangeMove && m_dragClip)
	{
		// In Alt+drag copy mode, keep grid snap active by default (Shift bypasses snap)
		const bool unquantized = m_moveCopyMode
			? ((me->modifiers() & Qt::ShiftModifier) != 0)
			: ((me->modifiers() & Qt::AltModifier) != 0);
		const int deltaTicks = tickAtX(pos.x()) - m_moveGrabTick;
		const int destStart = std::max(0, quantizeTick(m_moveOrigStartTick + deltaTicks, unquantized));

		AutomationClip::timeMap nextMap = m_moveOrigTimeMap;
		if (m_moveCopyMode || destStart != m_moveOrigStartTick)
		{
			if (!m_moveCopyMode)
			{
				eraseRangeFromTimeMap(nextMap, m_moveOrigStartTick, m_moveOrigEndTick);
			}
			applyPatternToTimeMap(m_dragClip, nextMap, m_movePattern, destStart);
		}
		m_dragClip->replaceTimeMap(nextMap);
		m_dragClip->changeLength(std::max(TimePos(4, 0), m_dragClip->timeMapLength()));
		setTimeSelection(destStart, destStart + m_movePattern.lengthTicks);
		if (Engine::getSong()) { Engine::getSong()->setModified(); }
		showRangeReadout(
			m_moveCopyMode ? tr("Copy pattern") : tr("Move pattern"),
			m_selStartTick, m_selEndTick, pos);
		update();
		me->accept();
		return;
	}

	if (m_dragMode == DragMode::PencilDraw && m_dragClip)
	{
		const bool unquantized = (me->modifiers() & Qt::AltModifier) != 0;
		const bool stepped = (me->modifiers() & Qt::ShiftModifier) != 0;
		applyPencilPoint(m_dragClip, tickAtX(pos.x()), valueAtY(pos.y()), unquantized, stepped);
		if (Engine::getSong()) { Engine::getSong()->setModified(); }
		showNodeReadout(m_dragClip, m_lastPencilTick, stepped);
		update();
		me->accept();
		return;
	}

	if (m_dragMode == DragMode::CurveBend && m_dragClip)
	{
		const bool fine = (me->modifiers() & Qt::ShiftModifier) != 0;
		if (fine != m_fineModeActive)
		{
			const auto& tm = m_dragClip->getTimeMap();
			if (const auto sIt = tm.constFind(m_bendStartTick); sIt != tm.constEnd())
			{
				m_bendStartCurve = CURVE(sIt);
			}
			m_bendStartY = static_cast<float>(pos.y());
			m_fineModeActive = fine;
		}
		const float baseScale = std::max(44.f, static_cast<float>(height()) * 0.8f);
		const float scale = fine ? (baseScale * CurveBendFineScale) : baseScale;
		const float deltaY = m_bendStartY - static_cast<float>(pos.y());
		float curve = std::clamp(m_bendStartCurve + deltaY / scale, -1.0f, 1.0f);
		if (std::abs(curve) < CurveZeroDetent) { curve = 0.0f; }

		m_dragClip->setSegmentCurve(TimePos(m_bendStartTick), curve);
		if (Engine::getSong()) { Engine::getSong()->setModified(); }
		showCurveReadout(m_dragClip, curve, pos);
		update();
		me->accept();
		return;
	}

	if (m_dragMode == DragMode::SegmentShift && m_dragClip)
	{
		const AutomatableModel* model = m_dragClip->firstObject();
		const float minV = model->minValue<float>();
		const float maxV = model->maxValue<float>();
		const bool fine = (me->modifiers() & Qt::ShiftModifier) != 0;
		if (fine != m_fineModeActive)
		{
			const auto& tm = m_dragClip->getTimeMap();
			if (const auto sIt = tm.constFind(m_segStartTick); sIt != tm.constEnd())
			{
				m_segOrigStartIn = INVAL(sIt);
				m_segOrigStartOut = OUTVAL(sIt);
			}
			if (const auto eIt = tm.constFind(m_segEndTick); eIt != tm.constEnd())
			{
				m_segOrigEndIn = INVAL(eIt);
				m_segOrigEndOut = OUTVAL(eIt);
			}
			m_segStartY = static_cast<float>(pos.y());
			m_fineModeActive = fine;
		}
		const float span = std::max(1.f, static_cast<float>(height() - 2 * VerticalMargin)) * (fine ? FineDragScale : 1.f);
		const float deltaVal = (m_segStartY - static_cast<float>(pos.y())) / span * (maxV - minV);

		const bool startContinuous = std::abs(m_segOrigStartOut - m_segOrigStartIn) <= 1e-5f;
		const bool endContinuous = std::abs(m_segOrigEndOut - m_segOrigEndIn) <= 1e-5f;
		const float newStartOut = snapValue(m_segOrigStartOut + deltaVal, model);
		const float newStartIn = startContinuous ? newStartOut : m_segOrigStartIn;
		const float newEndIn = snapValue(m_segOrigEndIn + deltaVal, model);
		const float newEndOut = endContinuous ? newEndIn : m_segOrigEndOut;

		const auto& tm = m_dragClip->getTimeMap();
		const auto sIt = tm.constFind(m_segStartTick);
		const auto eIt = tm.constFind(m_segEndTick);
		const float startCurve = (sIt != tm.constEnd()) ? CURVE(sIt) : 0.f;
		const float endCurve = (eIt != tm.constEnd()) ? CURVE(eIt) : 0.f;

		m_dragClip->putValues(TimePos(m_segStartTick), newStartIn, newStartOut, false, true);
		m_dragClip->setSegmentCurve(TimePos(m_segStartTick), startCurve);
		m_dragClip->putValues(TimePos(m_segEndTick), newEndIn, newEndOut, false, true);
		m_dragClip->setSegmentCurve(TimePos(m_segEndTick), endCurve);

		if (Engine::getSong()) { Engine::getSong()->setModified(); }
		showNodeReadout(m_dragClip, m_segStartTick, true);
		update();
		me->accept();
		return;
	}

	if (m_dragMode == DragMode::Node && m_dragNode && m_dragClip)
	{
		const QPoint adjPos = pos - m_dragOffset;
		const bool unquantized = (me->modifiers() & Qt::AltModifier) != 0;
		const bool fineMode = (me->modifiers() & Qt::ShiftModifier) != 0;
		const int tick = quantizeTick(tickAtX(adjPos.x()), unquantized);

		const AutomatableModel* model = m_dragClip->firstObject();
		float value = 0.f;
		if (fineMode)
		{
			if (!m_fineModeActive)
			{
				m_fineModeActive = true;
				const auto it = m_dragClip->getTimeMap().constFind(*m_dragNode);
				m_fineAnchorValue = (it != m_dragClip->getTimeMap().constEnd()) ? INVAL(it) : valueAtY(adjPos.y());
				m_fineAnchorY = static_cast<float>(pos.y());
			}
			const float span = std::max(1.f, static_cast<float>(height() - 2 * VerticalMargin)) * FineDragScale;
			const float delta = (m_fineAnchorY - static_cast<float>(pos.y())) / span
				* (model->maxValue<float>() - model->minValue<float>());
			value = snapValue(m_fineAnchorValue + delta, model);
		}
		else
		{
			m_fineModeActive = false;
			value = valueAtY(adjPos.y());
		}

		m_dragNode = m_dragClip->setDragValue(TimePos(tick), value, false, true);
		if (Engine::getSong()) { Engine::getSong()->setModified(); }
		showNodeReadout(m_dragClip, *m_dragNode);
		update();
		me->accept();
		return;
	}

	if (!me->buttons())
	{
		updateHover(pos, me->modifiers());
	}
	QWidget::mouseMoveEvent(me);
}


void InlineAutomationOverlay::mouseReleaseEvent(QMouseEvent* me)
{
	if (m_dragMode != DragMode::None && me->button() == Qt::LeftButton)
	{
		if (m_dragMode == DragMode::PendingClickOrSelect)
		{
			m_dragMode = DragMode::None;
			if (m_hadSelectionOnPress)
			{
				clearTimeSelection();
			}
			else
			{
				AutomationClip* clip = activeClip();
				if (!clip)
				{
					if (AutomatableModel* preview = displayedModel(); preview && track())
					{
						m_previewOverrideModel.clear();
						clip = track()->ensureInlineAutomation(preview);
					}
					else
					{
						openParamPicker();
						me->accept();
						return;
					}
				}
				if (clip)
				{
					clip->addJournalCheckPoint();
					clip->putValue(TimePos(m_pendingPressTick), valueAtY(m_pendingPressPos.y()), false, true);
					clip->changeLength(std::max(TimePos(4, 0), clip->timeMapLength()));
					if (Engine::getSong()) { Engine::getSong()->setModified(); }
				}
			}
			updateHover(position(me), me->modifiers());
			update();
			me->accept();
			return;
		}

		if (m_dragMode == DragMode::Node && m_dragClip)
		{
			m_dragClip->applyDragValue();
		}
		if (m_dragClip)
		{
			m_dragClip->changeLength(std::max(TimePos(4, 0), m_dragClip->timeMapLength()));
		}
		m_dragMode = DragMode::None;
		m_dragNode.reset();
		m_dragClip.clear();
		m_fineModeActive = false;
		m_lastPencilTick = -1;
		m_moveOrigTimeMap.clear();
		hideNodeReadout();
		m_hoverNode.reset();
		updateHover(position(me), me->modifiers());
		update();
		me->accept();
		return;
	}

	QWidget::mouseReleaseEvent(me);
}


void InlineAutomationOverlay::mouseDoubleClickEvent(QMouseEvent* me)
{
	if (me->button() != Qt::LeftButton)
	{
		me->ignore();
		return;
	}

	const QPoint pos = position(me);
	if (const HudHit hud = hudHitAt(pos); hud != HudHit::None)
	{
		if (hud == HudHit::PrevButton) { cycleDisplayedParameter(-1); }
		else if (hud == HudHit::NextButton) { cycleDisplayedParameter(1); }
		else if (hud == HudHit::DrawButton)
		{
			if (auto* gui = getGUI(); gui && gui->songEditor() && gui->songEditor()->m_editor)
			{
				gui->songEditor()->m_editor->toggleAutomationDrawMode();
			}
		}
		me->accept();
		return;
	}

	if (isDrawMode())
	{
		mousePressEvent(me);
		return;
	}

	AutomationClip* clip = activeClip();

	if (clip)
	{
		if (const auto seg = segmentAt(pos, false); seg && isOnCurveHandle(pos, *seg))
		{
			clip->addJournalCheckPoint();
			clip->setSegmentCurve(TimePos(seg->startTick), 0.0f);
			if (Engine::getSong()) { Engine::getSong()->setModified(); }
			update();
			me->accept();
			return;
		}
	}

	if (const auto node = clip ? nodeAt(pos) : std::nullopt)
	{
		const auto it = clip->getTimeMap().constFind(*node);
		if (it == clip->getTimeMap().constEnd()) { return; }

		const AutomatableModel* model = clip->firstObject();
		const float step = model->step<float>();
		int decimals = step > 0.f ? std::clamp(static_cast<int>(std::ceil(-std::log10(step))), 0, 6) : 3;
		if (step > 0.f && step < 1.f && std::abs(step - std::pow(10.f, std::floor(std::log10(step)))) > 1e-6f)
		{
			decimals = std::min(6, decimals + 1);
		}
		const AutomationNode current = it.value();
		const float oldCurve = current.getCurve();
		const float currentDisplay = model->scaledValue(current.getInValue());
		QPointer<AutomationClip> clipPtr(clip);

		bool ok = false;
		const double value = QInputDialog::getDouble(
			this,
			tr("Automation point"),
			tr("%1 (%2 to %3):").arg(labelForClip(clip)).arg(clip->getMin()).arg(clip->getMax()),
			currentDisplay,
			clip->getMin(),
			clip->getMax(),
			decimals,
			&ok);
		if (ok && clipPtr)
		{
			const AutomatableModel* liveModel = clipPtr->firstObject();
			const float unscaled = snapValue(liveModel->inverseScaledValue(static_cast<float>(value)), liveModel);
			if (std::abs(unscaled - current.getInValue()) > 1e-6f)
			{
				clipPtr->addJournalCheckPoint();
				if (current.getValueOffset() != 0.f)
				{
					clipPtr->putValues(TimePos(*node), unscaled, current.getOutValue(), false, true);
				}
				else
				{
					clipPtr->putValue(TimePos(*node), unscaled, false, true);
				}
				if (std::abs(oldCurve) > 1e-5f)
				{
					clipPtr->setSegmentCurve(TimePos(*node), oldCurve);
				}
				if (Engine::getSong()) { Engine::getSong()->setModified(); }
			}
		}
		me->accept();
		return;
	}

	QWidget::mouseDoubleClickEvent(me);
}


void InlineAutomationOverlay::contextMenuEvent(QContextMenuEvent* cme)
{
	if (m_dragMode != DragMode::None)
	{
		cme->accept();
		return;
	}
	if (m_skipContextMenu && cme->reason() == QContextMenuEvent::Mouse)
	{
		m_skipContextMenu = false;
		cme->accept();
		return;
	}

	const bool useSel = hasTimeSelection() && isInSelectionBand(cme->pos());
	const int insertTick = useSel ? m_selStartTick : quantizeTick(tickAtX(cme->x()), false);
	const int insertLen = useSel ? (m_selEndTick - m_selStartTick) : -1;

	QMenu menu(this);
	populateInlineAutomationMenu(&menu, m_trackView, insertTick, insertLen);
	menu.exec(cme->globalPos());
	cme->accept();
}


void InlineAutomationOverlay::dragEnterEvent(QDragEnterEvent* dee)
{
	if (SongEditor::abletonStyleAutomationEnabled()
		&& StringPairDrag::processDragEnterEvent(dee, QStringLiteral("automatable_model")))
	{
		return;
	}
	dee->ignore();
}


void InlineAutomationOverlay::dropEvent(QDropEvent* de)
{
	if (handleInlineAutomationDrop(m_trackView, de))
	{
		m_previewOverrideModel.clear();
		update();
		return;
	}
	de->ignore();
}


void InlineAutomationOverlay::leaveEvent(QEvent* e)
{
	m_hoverNode.reset();
	m_hoverSegment.reset();
	m_hoverCurveHandle = false;
	m_hoverCurve = false;
	m_hoverSelection = false;
	m_hoverHud = HudHit::None;
	update();
	QWidget::leaveEvent(e);
}


void InlineAutomationOverlay::wheelEvent(QWheelEvent* we)
{
	if (handleAltWheelSwitch(we))
	{
		return;
	}
	we->ignore();
}


void InlineAutomationOverlay::paintSelection(QPainter& p) const
{
	if (!hasTimeSelection()) { return; }

	const float x1 = std::max(0.f, xOfTick(m_selStartTick));
	const float x2 = std::min(static_cast<float>(width()), xOfTick(m_selEndTick));
	if (x2 <= x1) { return; }

	p.save();
	QColor fill = SelectionAccent;
	fill.setAlpha(m_hoverSelection || m_dragMode == DragMode::RangeMove ? 52 : 34);
	p.fillRect(QRectF(x1, 0.0, x2 - x1, height()), fill);

	// Top grab bar indicating the pattern can be dragged left/right
	QColor barFill = SelectionAccent;
	barFill.setAlpha(m_hoverSelection || m_dragMode == DragMode::RangeMove ? 130 : 85);
	p.fillRect(QRectF(x1, 0.0, x2 - x1, 6.0), barFill);

	QColor border = SelectionAccent;
	border.setAlpha(185);
	p.setPen(QPen(border, 1.25));
	p.drawLine(QPointF(x1, 0.0), QPointF(x1, height()));
	p.drawLine(QPointF(x2, 0.0), QPointF(x2, height()));
	p.restore();
}


void InlineAutomationOverlay::paintCurve(QPainter& p, const AutomationClip* clip, const QColor& stroke,
	bool drawFill, float penWidth) const
{
	if (!clip || !clip->hasAutomation()) { return; }
	const auto& tm = clip->getTimeMap();
	if (tm.isEmpty()) { return; }

	const float minVal = clip->getMin();
	const float maxVal = clip->getMax();
	const float span = std::max(1.f, static_cast<float>(height() - 2 * VerticalMargin));
	const auto valToY = [&](float val) -> float {
		if (maxVal <= minVal) { return height() / 2.f; }
		return VerticalMargin + (maxVal - val) * span / (maxVal - minVal);
	};

	const float w = static_cast<float>(width());
	const float bottomY = static_cast<float>(height() - VerticalMargin);

	QPainterPath curvePath;
	const auto firstIt = tm.begin();
	const float firstX = xOfTick(POS(firstIt));
	const float firstY = valToY(INVAL(firstIt));

	const int tickAtLeft = tickAtX(0.f);
	const float valAtLeft = (tickAtLeft < POS(firstIt)) ? INVAL(firstIt) : clip->valueAt(TimePos(tickAtLeft));
	curvePath.moveTo(0.f, valToY(valAtLeft));

	if (firstX > 0.f)
	{
		curvePath.lineTo(std::min(firstX, w), firstY);
	}

	const auto prog = clip->progressionType();
	for (auto it = tm.begin(); it != tm.end(); ++it)
	{
		const auto nit = std::next(it);
		const float x1 = xOfTick(POS(it));
		if (x1 > w) { break; }

		if (nit == tm.end())
		{
			const float outY = valToY(OUTVAL(it));
			if (x1 >= 0.f && OFFSET(it) != 0.f)
			{
				curvePath.lineTo(x1, outY);
			}
			curvePath.lineTo(w, outY);
			break;
		}

		const float x2 = xOfTick(POS(nit));
		if (x2 <= 0.f)
		{
			continue;
		}

		const float y1Out = valToY(OUTVAL(it));
		const float y2In = valToY(INVAL(nit));

		if (x1 >= 0.f && OFFSET(it) != 0.f)
		{
			curvePath.lineTo(x1, y1Out);
		}

		const bool curvedLinear = (prog == AutomationClip::ProgressionType::Linear)
			&& (std::abs(CURVE(it)) >= 1e-4f);

		if (prog == AutomationClip::ProgressionType::Discrete)
		{
			curvePath.lineTo(std::min(x2, w), y1Out);
			if (x2 <= w)
			{
				curvePath.lineTo(x2, y2In);
			}
		}
		else if (prog == AutomationClip::ProgressionType::Linear && !curvedLinear)
		{
			if (x2 <= w)
			{
				curvePath.lineTo(x2, y2In);
			}
			else
			{
				const float t = (w - x1) / std::max(1e-4f, x2 - x1);
				curvePath.lineTo(w, y1Out + t * (y2In - y1Out));
			}
		}
		else
		{
			const int startSegTick = POS(it);
			const int endSegTick = POS(nit);
			if (endSegTick - startSegTick >= 2)
			{
				const float startPx = std::max(0.f, x1);
				const float endPx = std::min(w, x2);
				for (float px = startPx + CurveStepPx; px < endPx; px += CurveStepPx)
				{
					const int tick = std::clamp(tickAtX(px), startSegTick + 1, endSegTick - 1);
					curvePath.lineTo(px, valToY(clip->valueAt(TimePos(tick))));
				}
			}
			if (x2 <= w)
			{
				curvePath.lineTo(x2, y2In);
			}
			else if (endSegTick - startSegTick >= 2)
			{
				const int tickW = std::clamp(tickAtX(w), startSegTick + 1, endSegTick - 1);
				curvePath.lineTo(w, valToY(clip->valueAt(TimePos(tickW))));
			}
			else
			{
				const float t = (w - x1) / std::max(1e-4f, x2 - x1);
				curvePath.lineTo(w, y1Out + t * (y2In - y1Out));
			}
		}
	}

	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);

	if (drawFill)
	{
		QPainterPath fillPath = curvePath;
		fillPath.lineTo(w, bottomY);
		fillPath.lineTo(0.f, bottomY);
		fillPath.closeSubpath();

		QLinearGradient grad(0.f, static_cast<float>(VerticalMargin), 0.f, bottomY);
		QColor topCol = stroke;
		topCol.setAlpha(60);
		QColor botCol = stroke;
		botCol.setAlpha(10);
		grad.setColorAt(0.0, topCol);
		grad.setColorAt(1.0, botCol);
		p.fillPath(fillPath, grad);
	}

	p.setPen(QPen(stroke, penWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.setBrush(Qt::NoBrush);
	p.drawPath(curvePath);
	p.restore();
}


void InlineAutomationOverlay::paintNodes(QPainter& p, const AutomationClip* clip) const
{
	if (!clip || !clip->hasAutomation()) { return; }
	const auto& tm = clip->getTimeMap();

	const bool muted = clip->isMuted();
	const QColor baseFill = muted ? MutedLineColor.lighter(115) : ActiveNodeFill;
	const QColor ringCol = muted ? MutedLineColor : ActiveLineColor;
	const QColor darkOutline(18, 22, 28, 230);

	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	float lastX = -NodeRadius * 2.f;
	const int minTick = std::max(0, tickAtX(-NodeHoverRadius * 2.f));
	for (auto it = tm.lowerBound(minTick); it != tm.end(); ++it)
	{
		const float x = xOfTick(POS(it));
		if (x > width() + NodeHoverRadius * 2.f) { break; }

		const bool highlighted = (m_dragNode && POS(it) == *m_dragNode)
			|| (m_hoverNode && POS(it) == *m_hoverNode);
		if (!highlighted && x - lastX < NodeRadius) { continue; }
		lastX = x;

		const float y = yOfValue(INVAL(it));
		if (highlighted)
		{
			p.setPen(QPen(ringCol, 2.0));
			p.setBrush(QColor(255, 255, 255));
			p.drawEllipse(QPointF(x, y), NodeHoverRadius, NodeHoverRadius);
		}
		else
		{
			p.setPen(QPen(darkOutline, 1.2));
			p.setBrush(baseFill);
			p.drawEllipse(QPointF(x, y), NodeRadius, NodeRadius);
		}
	}
	p.restore();
}


void InlineAutomationOverlay::paintCurveHandle(QPainter& p, const AutomationClip* clip) const
{
	if (!clip || !clip->hasAutomation() || isDrawMode()) { return; }
	if (m_dragMode != DragMode::None && m_dragMode != DragMode::CurveBend) { return; }

	int startTick = -1;
	int endTick = -1;
	bool active = false;

	if (m_dragMode == DragMode::CurveBend)
	{
		startTick = m_bendStartTick;
		endTick = m_bendEndTick;
		active = true;
	}
	else if (m_hoverSegment && m_hoverSegment->bendable)
	{
		startTick = m_hoverSegment->startTick;
		endTick = m_hoverSegment->endTick;
		active = m_hoverCurveHandle;
	}
	else
	{
		return;
	}

	const auto& tm = clip->getTimeMap();
	const auto sIt = tm.constFind(startTick);
	const auto eIt = tm.constFind(endTick);
	if (sIt == tm.constEnd() || eIt == tm.constEnd()) { return; }

	if (endTick - startTick < 2) { return; }

	const int midTick = startTick + (endTick - startTick) / 2;
	const float midX = xOfTick(midTick);
	const float midY = yOfValue(clip->valueAt(TimePos(midTick)));
	const float linearMidY = yOfValue(0.5f * (OUTVAL(sIt) + INVAL(eIt)));

	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);

	if (std::abs(midY - linearMidY) > 1.5f)
	{
		p.setPen(QPen(QColor(125, 224, 255, 110), 1.0, Qt::DashLine));
		p.drawLine(QPointF(midX, linearMidY), QPointF(midX, midY));
	}

	const float r = active ? 5.2f : 4.2f;
	QPolygonF diamond;
	diamond << QPointF(midX, midY - r)
			<< QPointF(midX + r, midY)
			<< QPointF(midX, midY + r)
			<< QPointF(midX - r, midY);

	if (active)
	{
		p.setPen(QPen(QColor(255, 255, 255), 1.5));
		p.setBrush(BendHandleColor);
	}
	else
	{
		p.setPen(QPen(BendHandleColor, 1.5));
		p.setBrush(QColor(18, 22, 28, 220));
	}
	p.drawPolygon(diamond);
	p.restore();
}


void InlineAutomationOverlay::paintHud(QPainter& p) const
{
	const HudLayout hud = computeHudLayout();
	if (!hud.container.isValid()) { return; }

	const bool compact = height() <= 36;
	const qreal radius = compact ? 3.0 : 4.0;

	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	if (m_dragMode != DragMode::None && m_dragMode != DragMode::PendingClickOrSelect)
	{
		p.setOpacity(0.35);
	}

	QFont f = font();
	f.setPixelSize(compact ? 9 : 10);
	p.setFont(f);

	QPainterPath bg;
	bg.addRoundedRect(QRectF(hud.container).adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
	p.fillPath(bg, QColor(18, 22, 28, m_hoverHud != HudHit::None ? 228 : 196));
	p.setPen(QPen(QColor(255, 255, 255, 42), 1.0));
	p.drawPath(bg);

	auto drawHoverBg = [&](const QRect& r, HudHit hit, bool checked = false) {
		if (!r.isValid()) { return; }
		if (checked)
		{
			QPainterPath hp;
			hp.addRoundedRect(QRectF(r).adjusted(1.0, 1.0, -1.0, -1.0), 2.5, 2.5);
			p.fillPath(hp, QColor(255, 98, 76, 85));
		}
		else if (m_hoverHud == hit)
		{
			QPainterPath hp;
			hp.addRoundedRect(QRectF(r).adjusted(1.0, 1.0, -1.0, -1.0), 2.5, 2.5);
			p.fillPath(hp, QColor(255, 255, 255, 28));
		}
	};

	drawHoverBg(hud.paramRect, HudHit::ParamButton);
	drawHoverBg(hud.prevRect, HudHit::PrevButton);
	drawHoverBg(hud.nextRect, HudHit::NextButton);
	drawHoverBg(hud.addRect, HudHit::AddButton);
	drawHoverBg(hud.drawRect, HudHit::DrawButton, isDrawMode());

	const AutomationClip* active = activeClip();
	const qreal dotR = compact ? 2.4 : 2.9;
	const QPointF dotCenter(hud.paramRect.left() + (compact ? 6.5 : 8.0), hud.paramRect.center().y() + 0.5);
	if (active && active->hasAutomation())
	{
		p.setPen(Qt::NoPen);
		p.setBrush(active->isMuted() ? MutedLineColor : ActiveLineColor);
		p.drawEllipse(dotCenter, dotR, dotR);
	}
	else
	{
		p.setPen(QPen(PreviewLineColor, 1.2));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(dotCenter, dotR - 0.2, dotR - 0.2);
	}

	const Track* t = track();
	const auto list = t ? t->inlineAutomations() : std::vector<AutomationClip*>{};
	const AutomatableModel* model = displayedModel();
	QString text;
	if (active)
	{
		int idx = 0;
		for (int i = 0; i < static_cast<int>(list.size()); ++i)
		{
			if (list[i] == active) { idx = i + 1; break; }
		}
		text = labelForClip(active);
		if (list.size() > 1)
		{
			text += QStringLiteral(" (%1/%2)").arg(idx).arg(list.size());
		}
		if (active->isMuted())
		{
			text += tr(" [M]");
		}
	}
	else if (model)
	{
		text = model->displayName().trimmed();
		if (text.isEmpty()) { text = tr("Automation"); }
	}
	else
	{
		text = tr("Automate…");
	}

	QFontMetrics fm(f);
	const QRect textRect = hud.paramRect.adjusted(compact ? 11 : 14, 0, compact ? -9 : -11, 0);
	const QString elided = fm.elidedText(text, Qt::ElideRight, std::max(10, textRect.width()));
	p.setPen(active ? QColor(238, 242, 246) : QColor(200, 206, 214));
	p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);

	const QPointF arrowCenter(hud.paramRect.right() - (compact ? 5.0 : 6.0), hud.paramRect.center().y() + 0.5);
	QPainterPath chevron;
	chevron.moveTo(arrowCenter.x() - 2.2, arrowCenter.y() - 1.1);
	chevron.lineTo(arrowCenter.x() + 2.2, arrowCenter.y() - 1.1);
	chevron.lineTo(arrowCenter.x(), arrowCenter.y() + 1.8);
	chevron.closeSubpath();
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(195, 202, 210));
	p.drawPath(chevron);

	const int divInset = compact ? 2 : 3;
	p.setPen(QPen(QColor(255, 255, 255, 32), 1.0));
	if (hud.prevRect.isValid())
	{
		p.drawLine(hud.prevRect.left(), hud.container.top() + divInset, hud.prevRect.left(), hud.container.bottom() - divInset);
		p.setPen(QColor(215, 220, 226));
		p.drawText(hud.prevRect, Qt::AlignCenter, QStringLiteral("‹"));

		p.setPen(QPen(QColor(255, 255, 255, 32), 1.0));
		p.drawLine(hud.nextRect.left(), hud.container.top() + divInset, hud.nextRect.left(), hud.container.bottom() - divInset);
		p.setPen(QColor(215, 220, 226));
		p.drawText(hud.nextRect, Qt::AlignCenter, QStringLiteral("›"));
	}

	p.setPen(QPen(QColor(255, 255, 255, 32), 1.0));
	p.drawLine(hud.addRect.left(), hud.container.top() + divInset, hud.addRect.left(), hud.container.bottom() - divInset);
	p.setPen(QColor(255, 134, 116));
	p.drawText(hud.addRect, Qt::AlignCenter, QStringLiteral("+"));

	p.setPen(QPen(QColor(255, 255, 255, 32), 1.0));
	p.drawLine(hud.drawRect.left(), hud.container.top() + divInset, hud.drawRect.left(), hud.container.bottom() - divInset);
	p.setPen(isDrawMode() ? QColor(255, 255, 255) : QColor(185, 192, 200));
	p.drawText(hud.drawRect, Qt::AlignCenter, QStringLiteral("✎"));

	p.restore();
}


void InlineAutomationOverlay::paintEvent(QPaintEvent*)
{
	QPainter p(this);

	// 1. Soft dark scrim so clips stay visible underneath while automation line pops
	p.fillRect(rect(), QColor(12, 15, 20, 105));

	// 2. Time-range selection highlight (if active)
	paintSelection(p);

	// 3. Subtle horizontal guide at midpoint
	p.setPen(QPen(QColor(255, 255, 255, 20), 1.0, Qt::DotLine));
	const int midY = height() / 2;
	p.drawLine(0, midY, width(), midY);

	const Track* t = track();
	const AutomationClip* active = activeClip();

	// 4. Faint ghost curves for other active inline automations on the same track
	if (t)
	{
		for (const AutomationClip* other : t->inlineAutomations())
		{
			if (!other || other == active || other->isMuted() || !other->hasAutomation()) { continue; }
			paintCurve(p, other, GhostLineColor, false, 1.25f);
		}
	}

	// 5. Active curve or dashed preview line
	if (active && active->hasAutomation())
	{
		const QColor stroke = active->isMuted() ? MutedLineColor : ActiveLineColor;
		paintCurve(p, active, stroke, !active->isMuted(), 2.0f);
		paintCurveHandle(p, active);
		paintNodes(p, active);
	}
	else if (const AutomatableModel* model = displayedModel())
	{
		const float y = yOfValue(model->inverseScaledValue(model->value<float>()));
		p.save();
		p.setRenderHint(QPainter::Antialiasing, true);
		p.setPen(QPen(PreviewLineColor, 1.6, Qt::DashLine));
		p.drawLine(QPointF(0.0, y), QPointF(width(), y));
		p.restore();
	}

	// 6. Compact Ableton-style HUD pill in top-left
	paintHud(p);
}

} // namespace lmms::gui
