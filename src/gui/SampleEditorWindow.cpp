/*
 * SampleEditorWindow.cpp - precise editor for the audio of a sample clip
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

#include "SampleEditorWindow.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProgressDialog>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "embed.h"
#include "Engine.h"
#include "FontHelper.h"
#include "GuiApplication.h"
#include "KeyboardShortcuts.h"
#include "lmms_math.h"
#include "MainWindow.h"
#include "PathUtil.h"
#include "SampleClip.h"
#include "SampleClipView.h"
#include "SamplePlayHandle.h"
#include "Song.h"
#include "SubWindow.h"
#include "Track.h"

namespace lmms::gui
{

namespace
{

constexpr int PeakFrames = 256;
constexpr int RulerHeight = 20;
//! Strip between ruler and waveform with the squares on the slices' edges and the transients
constexpr int MarkerStrip = 14;
constexpr int WaveTop = RulerHeight + MarkerStrip;
constexpr double EdgeSquareSize = 9.;
//! The fade handles live in this band at the top of the waveform, the clip's edges can be dragged below it
constexpr int FadeBand = 16;
constexpr double HandleRadius = 5.;
constexpr double GrabDistance = 7.;
//! Empty space left and right of the sample, so handles at its edges can be grabbed
constexpr double ViewPadding = 16.;
constexpr double MinFramesPerPixel = 1. / 64.;
constexpr double MinFadeWidthForCurveHandle = 24.;
constexpr double ZeroCrossingSearchSeconds = 0.01;

constexpr double MinGainDb = -48.;
constexpr double MaxGainDb = 24.;
constexpr double MinSpeedPercent = 10.;
constexpr double MaxSpeedPercent = 1000.;
constexpr double MaxPitch = 36.;

const QColor Background(18, 22, 28);
const QColor RulerBackground(30, 35, 43);
const QColor Accent(29, 226, 118);
const QColor OutsideWave(88, 98, 112);
const QColor CurveAccent(125, 224, 255);
const QColor SliceColor(255, 178, 84);

//! Find where the level jumps up. @p level gives the absolute level of a frame.
template<class Level>
std::vector<double> findTransients(long frames, double rate, const Level& level)
{
	const long hop = std::max(1l, std::lround(rate * 0.005));
	const auto minDistance = std::lround(0.05 * rate);
	std::vector<float> loudness(frames / hop);
	for (std::size_t i = 0; i < loudness.size(); ++i)
	{
		double sum = 0.;
		for (long f = i * hop; f < static_cast<long>(i + 1) * hop; ++f) { sum += level(f) * level(f); }
		loudness[i] = static_cast<float>(10. * std::log10(sum / hop + 1e-12));
	}
	if (loudness.empty()) { return {}; }
	const float floor = std::max(-60.f, *std::max_element(loudness.begin(), loudness.end()) - 40.f);

	std::vector<double> transients;
	for (std::size_t i = 0; i < loudness.size(); ++i)
	{
		// Compare with the loudest of the last 20 ms, so the wave of a low note doesn't count
		float before = -120.f;
		for (std::size_t j = i > 4 ? i - 4 : 0; j < i; ++j) { before = std::max(before, loudness[j]); }
		if (loudness[i] < floor || loudness[i] - before < 6.f) { continue; }

		// The hit may start anywhere in this hop or get loud only in the next one
		const long from = i * hop;
		const long to = std::min(frames, from + 2 * hop);
		float peak = 0.f;
		for (long f = from; f < to; ++f) { peak = std::max(peak, level(f)); }
		long start = from;
		while (start < to && level(start) < peak * 0.1f) { ++start; }
		if (transients.empty() || start - transients.back() >= minDistance) { transients.push_back(start); }
	}
	return transients;
}

} // namespace




SampleWaveEditor::SampleWaveEditor(QWidget* parent) :
	QWidget(parent)
{
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	setToolTip(tr("Click to place the cursor, drag to select, scroll to zoom, <Shift> + scroll to move sideways.\n"
		"Double-click to slice. Drag the orange square of a slice's edge to stretch the audio on both sides of it, or with "
		"<Shift> only the left side, and double-click it to remove the edge.\n"
		"Drag the clip's edges to trim it and the white squares to fade it. Hold <%1> to disable snapping.")
		.arg(UI_ALT_KEY));
}




void SampleWaveEditor::setClip(SampleClip* clip)
{
	m_clip = clip;
	m_buffer.reset();
	m_drag = Drag::None;
	m_hover = Drag::None;
	m_playhead.reset();
	m_knifeFrame.reset();
	m_activeSlice = -1;
	syncWithClip();
	m_cursor = clipStart();
	clearSelection();
	showRange(clipStart(), clipEnd());
}




void SampleWaveEditor::syncWithClip()
{
	const auto buffer = m_clip ? m_clip->sample().buffer() : nullptr;
	if (buffer != m_buffer)
	{
		// After changing the speed, keep showing the same part of the audio
		// (but editing a slice leaves everything before it where it is)
		const auto unslicedSize = buffer ? m_clip->unslicedBuffer()->size() : 0;
		const auto oldUnslicedSize = std::exchange(m_unslicedSize, unslicedSize);
		if (m_buffer && unslicedSize > 0 && oldUnslicedSize > 0 && unslicedSize != oldUnslicedSize)
		{
			const double scale = static_cast<double>(unslicedSize) / oldUnslicedSize;
			for (auto value : {&m_viewStart, &m_framesPerPixel, &m_cursor, &m_selectionAnchor, &m_selectionEnd})
			{
				*value *= scale;
			}
		}
		m_buffer = buffer;
		m_transients.reset();
		rebuildPeaks();
		m_cursor = std::clamp(m_cursor, std::min(0., clipStart()), std::max(sampleFrames(), clipEnd()));
		m_selectionAnchor = std::clamp(m_selectionAnchor, 0., sampleFrames());
		m_selectionEnd = std::clamp(m_selectionEnd, 0., sampleFrames());
		emit viewChanged();
	}
	if (m_clip && m_clip->sample().reversed() != m_transientsReversed)
	{
		m_transientsReversed = m_clip->sample().reversed();
		m_transients.reset();
	}
	if (m_activeSlice >= (m_clip ? m_clip->sliceCount() : 0)) { setActiveSlice(-1); }
	update();
}




void SampleWaveEditor::rebuildPeaks()
{
	const std::size_t frames = m_buffer ? m_buffer->size() : 0;
	for (auto& peaks : m_peaks) { peaks.assign((frames + PeakFrames - 1) / PeakFrames, Peak{}); }
	for (std::size_t i = 0; i < m_peaks[0].size(); ++i)
	{
		const auto first = i * PeakFrames;
		const auto last = std::min(frames, first + PeakFrames);
		const auto& frame = m_buffer->data()[first];
		auto left = Peak{frame.left(), frame.left()};
		auto right = Peak{frame.right(), frame.right()};
		for (auto f = first + 1; f < last; ++f)
		{
			const auto& next = m_buffer->data()[f];
			left = {std::min(left.min, next.left()), std::max(left.max, next.left())};
			right = {std::min(right.min, next.right()), std::max(right.max, next.right())};
		}
		m_peaks[0][i] = left;
		m_peaks[1][i] = right;
	}
}




double SampleWaveEditor::framesPerTick() const
{
	return m_clip ? Engine::framesPerTick(m_clip->sample().sampleRate()) : 1.;
}

double SampleWaveEditor::sampleFrames() const
{
	return m_buffer ? static_cast<double>(m_buffer->size()) : 0.;
}

double SampleWaveEditor::clipStart() const
{
	return m_clip ? m_clip->contentStart() * framesPerTick() : 0.;
}

double SampleWaveEditor::clipEnd() const
{
	return m_clip ? m_clip->contentEnd() * framesPerTick() : 0.;
}




float SampleWaveEditor::sampleAt(long frame, int channel) const
{
	const auto size = static_cast<long>(m_buffer->size());
	if (frame < 0 || frame >= size) { return 0.f; }
	const auto& f = m_buffer->data()[m_clip && m_clip->sample().reversed() ? size - 1 - frame : frame];
	return channel == 0 ? f.left() : f.right();
}




SampleWaveEditor::Peak SampleWaveEditor::peakOf(long from, long to, int channel) const
{
	const auto size = static_cast<long>(m_buffer->size());
	from = std::clamp(from, 0l, size);
	to = std::clamp(to, from, size);
	if (from == to) { return {}; }
	// The cached peaks are in buffer order
	if (m_clip && m_clip->sample().reversed()) { from = size - std::exchange(to, size - from); }

	auto result = Peak{std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()};
	const auto add = [&result](float min, float max) {
		result.min = std::min(result.min, min);
		result.max = std::max(result.max, max);
	};
	if (to - from >= 2 * PeakFrames)
	{
		for (long i = from / PeakFrames; i <= (to - 1) / PeakFrames; ++i)
		{
			add(m_peaks[channel][i].min, m_peaks[channel][i].max);
		}
	}
	else
	{
		for (long f = from; f < to; ++f)
		{
			const auto& frame = m_buffer->data()[f];
			const float value = channel == 0 ? frame.left() : frame.right();
			add(value, value);
		}
	}
	return result;
}




float SampleWaveEditor::peakLevel(double from, double to) const
{
	float level = 0.f;
	for (int channel : {0, 1})
	{
		const auto peak = peakOf(std::lround(from), std::lround(to), channel);
		level = std::max({level, std::abs(peak.min), std::abs(peak.max)});
	}
	return level;
}




double SampleWaveEditor::nearestZeroCrossing(double frame) const
{
	if (!m_clip || !m_buffer || m_buffer->empty()) { return frame; }

	const auto center = std::lround(frame);
	const auto range = std::lround(m_clip->sample().sampleRate() * ZeroCrossingSearchSeconds);
	const auto size = static_cast<long>(m_buffer->size());
	const auto level = [this](long f) { return sampleAt(f, 0) + sampleAt(f, 1); };
	const auto crosses = [&](long f) {
		if (f <= 0 || f >= size) { return f == 0 || f == size; }
		const float before = level(f - 1);
		const float after = level(f);
		return after == 0.f || (before < 0.f) != (after < 0.f);
	};
	for (long distance = 0; distance <= range; ++distance)
	{
		if (crosses(center - distance)) { return center - distance; }
		if (crosses(center + distance)) { return center + distance; }
	}
	return frame;
}




const std::vector<double>& SampleWaveEditor::transients() const
{
	if (!m_transients)
	{
		m_transients = m_clip && m_buffer
			? findTransients(static_cast<long>(m_buffer->size()), m_clip->sample().sampleRate(),
				[this](long f) { return std::max(std::abs(sampleAt(f, 0)), std::abs(sampleAt(f, 1))); })
			: std::vector<double>{};
	}
	return *m_transients;
}




double SampleWaveEditor::nearestGridPoint(double frame, double ticks) const
{
	// The song's grid, so take into account where the sample starts in the song
	const double origin = m_clip->startPosition().getTicks() + m_clip->startTimeOffset().getTicks();
	const double tick = std::round((frame / framesPerTick() + origin) / ticks) * ticks;
	return (tick - origin) * framesPerTick();
}




double SampleWaveEditor::snapped(double frame) const
{
	if (!m_clip) { return frame; }
	if (m_snap.ticks > 0.) { frame = nearestGridPoint(frame, m_snap.ticks); }
	else if (m_snap.transients && !transients().empty())
	{
		const auto next = std::lower_bound(transients().begin(), transients().end(), frame);
		if (next == transients().end()) { frame = transients().back(); }
		else if (next == transients().begin() || *next - frame < frame - *(next - 1)) { frame = *next; }
		else { frame = *(next - 1); }
		// Exactly on the hit, so don't look for a zero crossing
		return frame;
	}
	else if (m_snap.milliseconds > 0.)
	{
		const double step = m_snap.milliseconds * m_clip->sample().sampleRate() / 1000.;
		frame = std::round(std::round(frame / step) * step);
	}
	else { frame = std::round(frame); }
	return m_snapToZeroCrossings ? nearestZeroCrossing(frame) : frame;
}




void SampleWaveEditor::setCursorFrame(double frame)
{
	m_cursor = std::clamp(frame, std::min(0., clipStart()), std::max(sampleFrames(), clipEnd()));
	update();
	emit cursorChanged();
}




std::optional<std::pair<double, double>> SampleWaveEditor::selection() const
{
	if (m_selectionAnchor == m_selectionEnd) { return std::nullopt; }
	return std::minmax(m_selectionAnchor, m_selectionEnd);
}




void SampleWaveEditor::setSelection(double from, double to)
{
	m_selectionAnchor = std::clamp(from, 0., sampleFrames());
	m_selectionEnd = std::clamp(to, 0., sampleFrames());
	update();
	emit cursorChanged();
}

void SampleWaveEditor::clearSelection()
{
	m_selectionAnchor = m_selectionEnd = 0.;
	update();
	emit cursorChanged();
}

void SampleWaveEditor::setPlayhead(std::optional<double> frame)
{
	if (frame == m_playhead) { return; }
	m_playhead = frame;
	update();
}




void SampleWaveEditor::setKnifeMode(bool on)
{
	m_knifeMode = on;
	m_knifeFrame.reset();
	updateMouseCursor(Drag::None);
	update();
}

void SampleWaveEditor::setActiveSlice(int index)
{
	if (!m_clip || index >= m_clip->sliceCount()) { index = -1; }
	if (index == m_activeSlice) { return; }
	m_activeSlice = index;
	update();
	emit activeSliceChanged();
}

std::optional<std::pair<double, double>> SampleWaveEditor::sliceRange(int index) const
{
	if (!m_clip || index < 0 || index >= m_clip->sliceCount()) { return std::nullopt; }
	const auto edges = m_clip->sliceEdges();
	return std::pair{edges[index], edges[index + 1]};
}

int SampleWaveEditor::sliceAt(double frame) const
{
	if (!m_clip || m_clip->sliceCount() == 0) { return -1; }
	const auto edges = m_clip->sliceEdges();
	if (frame < 0. || frame >= edges.back()) { return -1; }
	return static_cast<int>(std::upper_bound(edges.begin(), edges.end(), frame) - edges.begin()) - 1;
}

int SampleWaveEditor::sliceEdgeAt(double x) const
{
	const auto edges = m_clip ? m_clip->sliceEdges() : std::vector<double>{};
	int best = -1;
	double bestDistance = GrabDistance;
	for (std::size_t i = 1; i < edges.size(); ++i)
	{
		const double distance = std::abs(xOf(edges[i]) - x);
		if (distance <= bestDistance)
		{
			best = static_cast<int>(i) - 1;
			bestDistance = distance;
		}
	}
	return best;
}




bool SampleWaveEditor::onEdgeSquare(const QPointF& pos) const
{
	const int edge = sliceEdgeAt(pos.x());
	return pos.y() >= RulerHeight && pos.y() < WaveTop && edge >= 0 && edge + 1 < m_clip->sliceCount();
}

double SampleWaveEditor::shownFrame(double frame) const
{
	const auto slice = sliceRange(m_dragSlice);
	if ((m_drag != Drag::WarpEdge && m_drag != Drag::StretchSlice) || !m_knifeFrame || !slice) { return frame; }
	const auto [start, edge] = *slice;
	const double moved = *m_knifeFrame;
	if (frame <= start) { return frame; }
	if (frame < edge) { return start + (frame - start) * (moved - start) / (edge - start); }
	const auto next = sliceRange(m_dragSlice + 1);
	if (m_drag == Drag::StretchSlice || !next) { return frame + moved - edge; }
	const double end = next->second;
	return frame < end ? moved + (frame - edge) * (end - moved) / (end - edge) : frame;
}

double SampleWaveEditor::sourceFrame(double shown) const
{
	const auto slice = sliceRange(m_dragSlice);
	if ((m_drag != Drag::WarpEdge && m_drag != Drag::StretchSlice) || !m_knifeFrame || !slice) { return shown; }
	const auto [start, edge] = *slice;
	const double moved = *m_knifeFrame;
	if (shown <= start) { return shown; }
	if (shown < moved) { return start + (shown - start) * (edge - start) / (moved - start); }
	const auto next = sliceRange(m_dragSlice + 1);
	if (m_drag == Drag::StretchSlice || !next) { return shown + edge - moved; }
	const double end = next->second;
	return shown < end ? edge + (shown - moved) * (end - edge) / (end - moved) : shown;
}




std::pair<double, double> SampleWaveEditor::scrollRange() const
{
	const double padding = ViewPadding * m_framesPerPixel;
	return {std::min(0., clipStart()) - padding, std::max(sampleFrames(), clipEnd()) + padding};
}




void SampleWaveEditor::setViewStart(double frame)
{
	const auto [first, last] = scrollRange();
	m_viewStart = std::clamp(frame, first, std::max(first, last - width() * m_framesPerPixel));
	update();
	emit viewChanged();
}




void SampleWaveEditor::zoom(double factor, double anchorX)
{
	const double anchor = frameAt(anchorX);
	const double all = std::max(sampleFrames(), clipEnd()) - std::min(0., clipStart());
	const double maxFramesPerPixel = std::max(MinFramesPerPixel, all / std::max(1., width() - 2. * ViewPadding));
	m_framesPerPixel = std::clamp(m_framesPerPixel / factor, MinFramesPerPixel, maxFramesPerPixel);
	setViewStart(anchor - anchorX * m_framesPerPixel);
}




void SampleWaveEditor::showRange(double from, double to)
{
	m_framesPerPixel = std::max(MinFramesPerPixel, (to - from) / std::max(1., width() - 2. * ViewPadding));
	m_viewStart = from - ViewPadding * m_framesPerPixel;
	zoom(1., 0.);
}




void SampleWaveEditor::resizeEvent(QResizeEvent* event)
{
	QWidget::resizeEvent(event);
	// Keep the same range in view
	if (event->oldSize().width() > 0)
	{
		m_framesPerPixel *= static_cast<double>(event->oldSize().width()) / std::max(1, width());
	}
	zoom(1., 0.);
}




QRectF SampleWaveEditor::waveRect() const
{
	return QRectF(0, WaveTop, width(), std::max(1, height() - WaveTop));
}




std::optional<QPointF> SampleWaveEditor::handlePos(Drag drag) const
{
	if (!m_clip) { return std::nullopt; }
	const double ticks = framesPerTick();
	const double start = clipStart();
	const double end = clipEnd();
	const double fadeIn = m_clip->fadeInTicks() * ticks;
	const double fadeOut = m_clip->fadeOutTicks() * ticks;
	const auto wave = waveRect();
	const double top = wave.top() + HandleRadius + 2.;

	switch (drag)
	{
	case Drag::Start:
	case Drag::End:
		// Clips in patterns always are as long as the pattern
		if (!m_clip->manuallyResizable()) { return std::nullopt; }
		return QPointF(xOf(drag == Drag::Start ? start : end), wave.center().y());
	case Drag::FadeIn:
		return QPointF(xOf(start + fadeIn), top);
	case Drag::FadeOut:
		return QPointF(xOf(end - fadeOut), top);
	case Drag::FadeInCurve:
	case Drag::FadeOutCurve:
	{
		// On the curve, halfway through the fade; overlapping fades are squeezed until they meet
		const double squeeze = std::min(1., (end - start) / std::max(1e-9, fadeIn + fadeOut));
		const double length = (drag == Drag::FadeInCurve ? fadeIn : fadeOut) * squeeze;
		if (length / m_framesPerPixel < MinFadeWidthForCurveHandle) { return std::nullopt; }
		const double frame = drag == Drag::FadeInCurve ? start + length / 2. : end - length / 2.;
		const double clipOrigin = -m_clip->startTimeOffset().getTicks() * ticks;
		const double gain = m_clip->envelope(frame - clipOrigin, ticks);
		return QPointF(xOf(frame), wave.bottom() - gain * wave.height());
	}
	default:
		return std::nullopt;
	}
}




SampleWaveEditor::Drag SampleWaveEditor::dragAt(const QPointF& pos) const
{
	if (!m_clip || pos.y() < WaveTop) { return Drag::None; }

	for (auto drag : {Drag::FadeInCurve, Drag::FadeOutCurve})
	{
		const auto handle = handlePos(drag);
		if (handle && std::hypot(handle->x() - pos.x(), handle->y() - pos.y()) <= GrabDistance) { return drag; }
	}

	const bool inFadeBand = pos.y() < WaveTop + FadeBand;
	const auto left = inFadeBand ? Drag::FadeIn : Drag::Start;
	const auto right = inFadeBand ? Drag::FadeOut : Drag::End;
	const auto distance = [&](Drag drag) {
		const auto handle = handlePos(drag);
		return handle ? std::abs(handle->x() - pos.x()) : std::numeric_limits<double>::max();
	};
	const double toLeft = distance(left);
	const double toRight = distance(right);
	if (std::min(toLeft, toRight) > GrabDistance) { return Drag::None; }
	if (toLeft == toRight) { return pos.x() < handlePos(left)->x() ? left : right; }
	return toLeft < toRight ? left : right;
}




void SampleWaveEditor::updateMouseCursor(Drag drag)
{
	switch (drag)
	{
	case Drag::None:
	case Drag::Select: setCursor(m_knifeMode ? Qt::SplitHCursor : Qt::IBeamCursor); break;
	case Drag::Knife: setCursor(Qt::SplitHCursor); break;
	case Drag::Pan: setCursor(Qt::ClosedHandCursor); break;
	case Drag::FadeInCurve:
	case Drag::FadeOutCurve: setCursor(Qt::SizeVerCursor); break;
	default: setCursor(Qt::SizeHorCursor); break;
	}
}




void SampleWaveEditor::mousePressEvent(QMouseEvent* event)
{
	if (!m_clip || m_drag != Drag::None) { return; }
	const QPointF pos = event->pos();
	m_dragStart = pos;
	m_dragEdited = false;

	if (event->button() == Qt::MiddleButton)
	{
		m_drag = Drag::Pan;
		m_dragStartValue = m_viewStart;
	}
	else if (event->button() == Qt::RightButton)
	{
		// Right-clicking a slice's edge removes it
		const int edge = sliceEdgeAt(pos.x());
		if (edge >= 0 && edge + 1 < m_clip->sliceCount()) { emit joinRequested(edge); }
		return;
	}
	else if (event->button() == Qt::LeftButton && !(event->modifiers() & Qt::ShiftModifier) && onEdgeSquare(pos))
	{
		m_drag = Drag::WarpEdge;
		m_dragSlice = sliceEdgeAt(pos.x());
		m_dragStartValue = sliceRange(m_dragSlice)->second;
		m_knifeFrame = m_dragStartValue;
	}
	else if (event->button() == Qt::LeftButton && m_knifeMode)
	{
		// The knife never grabs the clip's edges or fades
		m_drag = Drag::Knife;
		m_knifeStart = std::clamp(event->modifiers() & Qt::AltModifier ? std::round(frameAt(pos.x()))
			: snapped(frameAt(pos.x())), 0., sampleFrames());
		m_knifeFrame = m_knifeStart;
	}
	else if (event->button() == Qt::LeftButton && event->modifiers() & Qt::ShiftModifier && sliceEdgeAt(pos.x()) >= 0)
	{
		m_drag = Drag::StretchSlice;
		m_dragSlice = sliceEdgeAt(pos.x());
		m_dragStartValue = sliceRange(m_dragSlice)->second;
		m_knifeFrame = m_dragStartValue;
	}
	else if (event->button() == Qt::LeftButton)
	{
		m_drag = event->modifiers() & Qt::ShiftModifier ? Drag::None : dragAt(pos);
		if (m_drag == Drag::None)
		{
			m_drag = Drag::Select;
			const double frame = std::clamp(
				event->modifiers() & Qt::AltModifier ? std::round(frameAt(pos.x())) : snapped(frameAt(pos.x())),
				0., sampleFrames());
			if (event->modifiers() & Qt::ShiftModifier)
			{
				// Extend the selection, or start one at the cursor
				const double anchor = selection() ? m_selectionAnchor : m_cursor;
				setSelection(anchor, frame);
			}
			else
			{
				m_selectionAnchor = m_selectionEnd = frame;
				setCursorFrame(frame);
				setActiveSlice(sliceAt(frameAt(pos.x())));
			}
		}
		else if (m_drag == Drag::FadeInCurve) { m_dragStartValue = m_clip->fadeInCurve(); }
		else if (m_drag == Drag::FadeOutCurve) { m_dragStartValue = m_clip->fadeOutCurve(); }
		else
		{
			m_dragStartValue = frameAt(handlePos(m_drag)->x());
			m_dragLimits = {std::min(0., clipStart()), std::max(sampleFrames(), clipEnd())};
		}
	}
	updateMouseCursor(m_drag);
	update();
}




void SampleWaveEditor::mouseMoveEvent(QMouseEvent* event)
{
	if (!m_clip) { return; }
	const QPointF pos = event->pos();

	if (m_drag == Drag::None)
	{
		if (onEdgeSquare(pos))
		{
			m_hover = Drag::WarpEdge;
			m_knifeFrame.reset();
			setCursor(Qt::SizeHorCursor);
			update();
			return;
		}
		if (m_knifeMode)
		{
			m_hover = Drag::None;
			updateMouseCursor(Drag::Knife);
			const double frame = event->modifiers() & Qt::AltModifier ? std::round(frameAt(pos.x())) : snapped(frameAt(pos.x()));
			m_knifeFrame = std::clamp(frame, 0., sampleFrames());
			update();
			return;
		}
		const bool onSliceEdge = event->modifiers() & Qt::ShiftModifier && sliceEdgeAt(pos.x()) >= 0;
		const auto hover = onSliceEdge ? Drag::StretchSlice : dragAt(pos);
		updateMouseCursor(hover);
		if (hover != m_hover)
		{
			m_hover = hover;
			update();
		}
		return;
	}
	if (m_drag == Drag::Pan)
	{
		setViewStart(m_dragStartValue - (pos.x() - m_dragStart.x()) * m_framesPerPixel);
		return;
	}

	if (m_drag == Drag::WarpEdge)
	{
		const auto left = sliceRange(m_dragSlice);
		const auto right = sliceRange(m_dragSlice + 1);
		if (!left || !right) { return; }
		// Between the neighboring edges, and within the speeds that can be set
		const double leftFrames = (left->second - left->first) * m_clip->sliceEdit(m_dragSlice).speed;
		const double rightFrames = (right->second - right->first) * m_clip->sliceEdit(m_dragSlice + 1).speed;
		const double slowest = MinSpeedPercent / 100.;
		const double fastest = MaxSpeedPercent / 100.;
		const double first = std::max(left->first + leftFrames / fastest + 1., right->second - rightFrames / slowest);
		const double last = std::min(right->second - rightFrames / fastest - 1., left->first + leftFrames / slowest);
		const double frame = m_dragStartValue + (pos.x() - m_dragStart.x()) * m_framesPerPixel;
		const double placed = std::round(event->modifiers() & Qt::AltModifier ? frame : snapped(frame));
		m_knifeFrame = first < last ? std::clamp(placed, first, last) : m_dragStartValue;
		update();
		return;
	}
	if (m_drag == Drag::Knife || m_drag == Drag::StretchSlice)
	{
		// Only previewed as a line until the button is released, as rendering slices can take a while
		const double frame = m_drag == Drag::Knife ? frameAt(pos.x())
			: m_dragStartValue + (pos.x() - m_dragStart.x()) * m_framesPerPixel;
		const double placed = event->modifiers() & Qt::AltModifier ? std::round(frame) : snapped(frame);
		m_knifeFrame = m_drag == Drag::Knife ? std::clamp(placed, 0., sampleFrames())
			: std::max(placed, sliceRange(m_dragSlice) ? sliceRange(m_dragSlice)->first + 1. : 0.);
		update();
		return;
	}

	// A click on a handle must not change anything
	if (m_drag != Drag::Select && !m_dragEdited)
	{
		if (std::hypot(pos.x() - m_dragStart.x(), pos.y() - m_dragStart.y()) < 2.) { return; }
		m_dragEdited = true;
		emit editStarted();
	}

	const bool noSnap = event->modifiers() & Qt::AltModifier;
	const auto place = [&](double frame) { return noSnap ? std::round(frame) : snapped(frame); };
	const double dragged = m_dragStartValue + (pos.x() - m_dragStart.x()) * m_framesPerPixel;
	const double ticks = framesPerTick();

	switch (m_drag)
	{
	case Drag::Select:
		// Reaching the border scrolls, so selections can be longer than the view
		if (pos.x() < 0) { setViewStart(m_viewStart + pos.x() * m_framesPerPixel); }
		else if (pos.x() > width()) { setViewStart(m_viewStart + (pos.x() - width()) * m_framesPerPixel); }
		if (std::abs(pos.x() - m_dragStart.x()) >= 2. || selection())
		{
			setSelection(m_selectionAnchor, place(frameAt(std::clamp(pos.x(), 0., static_cast<double>(width())))));
		}
		break;
	case Drag::Start:
		m_clip->setContentRange(std::clamp(place(dragged), m_dragLimits.first, clipEnd() - 1.) / ticks, m_clip->contentEnd());
		break;
	case Drag::End:
		m_clip->setContentRange(m_clip->contentStart(), std::clamp(place(dragged), clipStart() + 1., m_dragLimits.second) / ticks);
		break;
	case Drag::FadeIn:
		m_clip->setFadeInTicks((place(dragged) - clipStart()) / ticks);
		break;
	case Drag::FadeOut:
		m_clip->setFadeOutTicks((clipEnd() - place(dragged)) / ticks);
		break;
	case Drag::FadeInCurve:
	case Drag::FadeOutCurve:
	{
		const double scale = std::max(44., waveRect().height() * 0.8);
		double curve = std::clamp(m_dragStartValue + (m_dragStart.y() - pos.y()) / scale, -1., 1.);
		if (std::abs(curve) < 0.04) { curve = 0.; }
		if (m_drag == Drag::FadeInCurve) { m_clip->setFadeInCurve(static_cast<float>(curve)); }
		else { m_clip->setFadeOutCurve(static_cast<float>(curve)); }
		break;
	}
	default:
		break;
	}
}




void SampleWaveEditor::mouseReleaseEvent(QMouseEvent* event)
{
	const auto drag = std::exchange(m_drag, Drag::None);
	const bool moved = std::abs(event->pos().x() - m_dragStart.x()) >= 3.;
	const auto knifeFrame = std::exchange(m_knifeFrame, std::nullopt);
	if (m_clip && knifeFrame)
	{
		if (drag == Drag::WarpEdge) { if (moved) { emit edgeWarped(m_dragSlice, *knifeFrame); } }
		else if (drag == Drag::Knife) { emit sliceRequested(m_knifeStart, moved ? *knifeFrame : m_knifeStart); }
		else if (const auto range = sliceRange(m_dragSlice); drag == Drag::StretchSlice && range && moved)
		{
			emit sliceStretched(m_dragSlice, *knifeFrame - range->first);
		}
	}
	m_hover = dragAt(event->pos());
	updateMouseCursor(m_hover);
	update();
	emit viewChanged();
}




void SampleWaveEditor::mouseDoubleClickEvent(QMouseEvent* event)
{
	if (!m_clip || event->button() != Qt::LeftButton) { return; }
	if (onEdgeSquare(event->pos()))
	{
		emit joinRequested(sliceEdgeAt(event->pos().x()));
		return;
	}
	if (m_knifeMode)
	{
		mousePressEvent(event);
		return;
	}
	switch (dragAt(event->pos()))
	{
	// Like in the Song Editor, double-clicking a handle resets it
	case Drag::FadeIn:
		emit editStarted();
		m_clip->setFadeInTicks(0.);
		m_clip->setFadeInCurve(0.f);
		break;
	case Drag::FadeOut:
		emit editStarted();
		m_clip->setFadeOutTicks(0.);
		m_clip->setFadeOutCurve(0.f);
		break;
	case Drag::FadeInCurve:
		emit editStarted();
		m_clip->setFadeInCurve(0.f);
		break;
	case Drag::FadeOutCurve:
		emit editStarted();
		m_clip->setFadeOutCurve(0.f);
		break;
	case Drag::None:
	{
		// Hits are easy to aim at, so prefer one that is close by
		double frame = event->modifiers() & Qt::AltModifier ? std::round(frameAt(event->pos().x()))
			: snapped(frameAt(event->pos().x()));
		if (event->pos().y() >= RulerHeight && event->pos().y() < WaveTop)
		{
			for (const double transient : transients())
			{
				if (std::abs(xOf(transient) - event->pos().x()) <= GrabDistance) { frame = transient; }
			}
		}
		emit sliceRequested(frame, frame);
		break;
	}
	default:
		break;
	}
}




void SampleWaveEditor::leaveEvent(QEvent* event)
{
	if (m_drag == Drag::None) { m_knifeFrame.reset(); }
	update();
	QWidget::leaveEvent(event);
}




void SampleWaveEditor::wheelEvent(QWheelEvent* event)
{
	event->accept();
	const auto delta = event->angleDelta();
	const bool sideways = std::abs(delta.x()) > std::abs(delta.y());
	if (sideways || event->modifiers() & Qt::ShiftModifier)
	{
		// A notch (120) moves by an eighth of the view
		const double units = sideways ? delta.x() : delta.y();
		setViewStart(m_viewStart - units / 120. * width() / 8. * m_framesPerPixel);
	}
	else if (delta.y() != 0) { zoom(std::exp2(delta.y() / 240.), event->position().x()); }
}




void SampleWaveEditor::paintRuler(QPainter& p)
{
	p.fillRect(QRect(0, 0, width(), RulerHeight), RulerBackground);
	if (!m_clip) { return; }

	const double rate = m_clip->sample().sampleRate();
	const double secondsPerPixel = m_framesPerPixel / rate;
	// The smallest 1, 2 or 5 times a power of ten that leaves room for the labels
	const double minStep = 80. * secondsPerPixel;
	double step = std::pow(10., std::floor(std::log10(minStep)));
	for (double factor : {2., 2.5, 2.})
	{
		if (step >= minStep) { break; }
		step *= factor;
	}
	const int decimals = std::clamp(static_cast<int>(std::ceil(-std::log10(step) - 1e-9)), 0, 6);

	p.setFont(adjustedToPixelSize(p.font(), 10));
	const auto last = static_cast<long>(std::floor(frameAt(width()) / rate / step));
	for (auto i = static_cast<long>(std::ceil(m_viewStart / rate / step)); i <= last; ++i)
	{
		const double x = xOf(i * step * rate);
		p.setPen(QColor(96, 106, 120));
		p.drawLine(QPointF(x, RulerHeight - 6), QPointF(x, RulerHeight));
		p.setPen(QColor(190, 198, 208));
		p.drawText(QPointF(x + 3, RulerHeight - 7), QString("%1 s").arg(i * step, 0, 'f', decimals));
	}
}




void SampleWaveEditor::paintLane(QPainter& p, const QRectF& lane, int channel)
{
	const double middle = lane.center().y();
	const double half = lane.height() / 2. - 3.;
	p.setPen(QColor(255, 255, 255, 40));
	p.drawLine(QPointF(0, middle), QPointF(width(), middle));

	const double ticks = framesPerTick();
	const double start = clipStart();
	const double end = clipEnd();
	const double clipOrigin = -m_clip->startTimeOffset().getTicks() * ticks;
	const float gain = m_clip->gain();
	const bool hasEnvelope = m_clip->hasEnvelope();
	const auto inside = [&](double frame) { return frame >= start && frame < end; };
	// Draw what is heard: with gain, and with the fades inside the clip
	const auto gainAt = [&](double frame) {
		return inside(frame) && hasEnvelope ? gain * m_clip->envelope(frame - clipOrigin, ticks) : gain;
	};
	const auto y = [&](float value) { return middle - std::clamp(value, -1.f, 1.f) * half; };

	if (m_framesPerPixel >= 1.)
	{
		float lastMin = 0.f;
		float lastMax = 0.f;
		for (int x = 0; x < width(); ++x)
		{
			const auto from = static_cast<long>(std::floor(sourceFrame(frameAt(x))));
			const auto to = std::max(from + 1, static_cast<long>(std::floor(sourceFrame(frameAt(x + 1)))));
			if (to <= 0 || from >= static_cast<long>(m_buffer->size())) { continue; }
			const double center = shownFrame((from + to) / 2.);
			const auto peak = peakOf(from, to, channel);
			const float g = gainAt(center);
			const float min = peak.min * g;
			const float max = peak.max * g;
			p.setPen(inside(center) ? Accent : OutsideWave);
			// Connect to the previous column, otherwise steep waves fall apart into dots
			const double top = y(std::max(max, lastMin));
			const double bottom = y(std::min(min, lastMax));
			p.drawLine(QPointF(x + 0.5, top), QPointF(x + 0.5, std::max(bottom, top + 0.5)));
			lastMin = min;
			lastMax = max;
		}
		return;
	}

	// Zoomed in to single frames
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	const auto first = std::max(0l, static_cast<long>(std::floor(sourceFrame(m_viewStart))) - 1);
	const auto last = std::min(static_cast<long>(m_buffer->size()) - 1,
		static_cast<long>(std::ceil(sourceFrame(frameAt(width())))) + 1);
	const bool dots = m_framesPerPixel < 1. / 6.;
	QPointF previous;
	for (long f = first; f <= last; ++f)
	{
		const QPointF point(xOf(shownFrame(f)), y(sampleAt(f, channel) * gainAt(f)));
		const QColor color = inside(f) ? Accent : OutsideWave;
		p.setPen(QPen(color, 1.2));
		if (f > first) { p.drawLine(previous, point); }
		if (dots)
		{
			p.setBrush(color);
			p.drawEllipse(point, 2., 2.);
		}
		previous = point;
	}
	p.restore();
}




void SampleWaveEditor::paintSlices(QPainter& p)
{
	const auto wave = waveRect();
	const auto edges = m_clip->sliceEdges();
	p.save();
	p.setFont(adjustedToPixelSize(p.font(), 10));
	for (std::size_t i = 0; i + 1 < edges.size(); ++i)
	{
		const double left = xOf(shownFrame(edges[i]));
		const double right = xOf(shownFrame(edges[i + 1]));
		if (right < 0. || left > width()) { continue; }
		if (i > 0)
		{
			p.setPen(QPen(SliceColor, 1.2));
			p.drawLine(QPointF(left, RulerHeight + 2.), QPointF(left, wave.bottom()));
		}

		// Number the slices and say what was done to them
		const auto edit = m_clip->sliceEdit(static_cast<int>(i));
		auto text = QString::number(i + 1);
		if (edit.reversed) { text += "  " + tr("reversed"); }
		if (std::abs(edit.speed - 1.) > 5e-5) { text += QString("  %1%").arg(edit.speed * 100., 0, 'f', 1); }
		if (std::abs(edit.pitch) > 5e-3) { text += QString("  %1 st").arg(edit.pitch, 0, 'f', 1); }
		if (edit.gain <= dbfsToAmp(MinGainDb)) { text += "  " + tr("silent"); }
		else if (edit.gain != 1.f) { text += QString("  %1 dB").arg(ampToDbfs(edit.gain), 0, 'f', 1); }
		const double visibleLeft = std::max(0., left);
		const auto label = QRectF(visibleLeft + 4., wave.bottom() - 16., right - visibleLeft - 8., 14.);
		if (label.width() < 8.) { continue; }
		p.setPen(static_cast<int>(i) == m_activeSlice ? QColor(Qt::white) : SliceColor);
		p.drawText(label, Qt::AlignLeft | Qt::AlignVCenter, p.fontMetrics().elidedText(text, Qt::ElideRight, label.width()));
	}
	p.restore();
}




void SampleWaveEditor::paintMarkerStrip(QPainter& p)
{
	p.fillRect(QRect(0, RulerHeight, width(), MarkerStrip), QColor(24, 28, 35));
	p.save();
	p.setRenderHint(QPainter::Antialiasing);

	p.setPen(Qt::NoPen);
	p.setBrush(QColor(140, 150, 164));
	double lastX = -100.;
	for (const double transient : transients())
	{
		const double x = xOf(shownFrame(transient));
		if (x < 0. || x > width() || x - lastX < 5.) { continue; }
		p.drawPolygon(QPolygonF{{QPointF(x - 3., WaveTop - 6.), QPointF(x + 3., WaveTop - 6.), QPointF(x, WaveTop - 1.)}});
		lastX = x;
	}

	const auto edges = m_clip->sliceEdges();
	const int hovered = m_drag == Drag::WarpEdge || m_drag == Drag::StretchSlice ? m_dragSlice
		: m_hover == Drag::WarpEdge ? sliceEdgeAt(mapFromGlobal(QCursor::pos()).x()) : -1;
	for (std::size_t i = 1; i + 1 < edges.size(); ++i)
	{
		const double x = xOf(shownFrame(edges[i]));
		if (x < -EdgeSquareSize || x > width() + EdgeSquareSize) { continue; }
		p.setPen(QPen(QColor(0, 0, 0, 200), 1));
		p.setBrush(static_cast<int>(i) - 1 == hovered ? QColor(Qt::white) : SliceColor);
		p.drawRect(QRectF(x - EdgeSquareSize / 2., RulerHeight + 2.5, EdgeSquareSize, EdgeSquareSize));
	}
	p.restore();
}




void SampleWaveEditor::paintHandles(QPainter& p)
{
	const auto wave = waveRect();
	const double ticks = framesPerTick();
	const double start = clipStart();
	const double end = clipEnd();
	p.save();
	p.setRenderHint(QPainter::Antialiasing);

	if (m_clip->fadeInTicks() > 0. || m_clip->fadeOutTicks() > 0.)
	{
		const double clipOrigin = -m_clip->startTimeOffset().getTicks() * ticks;
		const double from = std::max(0., xOf(start));
		const double to = std::min<double>(width(), xOf(end));
		QPainterPath curve;
		for (double x = from; x <= to; x += 1.)
		{
			const double y = wave.bottom() - m_clip->envelope(frameAt(x) - clipOrigin, ticks) * wave.height();
			if (curve.elementCount() == 0) { curve.moveTo(x, y); }
			else { curve.lineTo(x, y); }
		}
		p.strokePath(curve, QPen(QColor(255, 255, 255, 170), 1.3));
	}

	const auto active = [this](Drag drag) { return m_drag == drag || (m_drag == Drag::None && m_hover == drag); };
	for (auto drag : {Drag::Start, Drag::End})
	{
		const double x = xOf(drag == Drag::Start ? start : end);
		const bool movable = handlePos(drag).has_value();
		p.setPen(QPen(active(drag) ? Qt::white : Accent, active(drag) ? 2. : 1.4));
		p.drawLine(QPointF(x, wave.top()), QPointF(x, wave.bottom()));
		if (!movable) { continue; }
		// A grip in the middle that points into the clip
		const double direction = drag == Drag::Start ? 1. : -1.;
		p.setBrush(active(drag) ? QColor(Qt::white) : Accent);
		p.drawPolygon(QPolygonF{{QPointF(x, wave.center().y() - 7), QPointF(x + direction * 7, wave.center().y()),
			QPointF(x, wave.center().y() + 7)}});
	}

	for (auto drag : {Drag::FadeIn, Drag::FadeOut})
	{
		const auto pos = handlePos(drag);
		p.setPen(QPen(QColor(0, 0, 0, 200), 1));
		p.setBrush(active(drag) ? Accent : QColor(240, 244, 248, 230));
		p.drawRect(QRectF(pos->x() - HandleRadius, pos->y() - HandleRadius, 2 * HandleRadius, 2 * HandleRadius));
	}
	for (auto drag : {Drag::FadeInCurve, Drag::FadeOutCurve})
	{
		const auto pos = handlePos(drag);
		if (!pos) { continue; }
		const double r = HandleRadius;
		p.setPen(QPen(active(drag) ? QColor(Qt::white) : CurveAccent, 1.5));
		p.setBrush(active(drag) ? CurveAccent : Background);
		p.drawPolygon(QPolygonF{{*pos + QPointF(0, -r), *pos + QPointF(r, 0), *pos + QPointF(0, r), *pos + QPointF(-r, 0)}});
	}
	p.restore();
}




void SampleWaveEditor::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.fillRect(rect(), Background);
	paintRuler(p);
	if (!m_clip || !m_buffer || m_buffer->empty()) { return; }

	const auto wave = waveRect();
	const double start = xOf(clipStart());
	const double end = xOf(clipEnd());
	const auto fill = [&](double from, double to, const QColor& color) {
		from = std::clamp<double>(from, 0., width());
		to = std::clamp<double>(to, 0., width());
		if (to > from) { p.fillRect(QRectF(from, wave.top(), to - from, wave.height()), color); }
	};
	fill(start, end, QColor(Accent.red(), Accent.green(), Accent.blue(), 22));

	// The song's beats
	const double ticks = framesPerTick();
	const double origin = m_clip->startPosition().getTicks() + m_clip->startTimeOffset().getTicks();
	const double ticksPerBeat = static_cast<double>(DefaultTicksPerBar) / Engine::getSong()->getTimeSigModel().getDenominator();
	if (ticksPerBeat * ticks / m_framesPerPixel >= 8.)
	{
		const auto lastBeat = static_cast<long>(std::floor((frameAt(width()) / ticks + origin) / ticksPerBeat));
		for (auto beat = static_cast<long>(std::ceil((m_viewStart / ticks + origin) / ticksPerBeat)); beat <= lastBeat; ++beat)
		{
			const double tick = beat * ticksPerBeat;
			const bool bar = std::fmod(tick, TimePos::ticksPerBar()) == 0.;
			p.setPen(QColor(255, 255, 255, bar ? 60 : 24));
			const double x = xOf((tick - origin) * ticks);
			p.drawLine(QPointF(x, wave.top()), QPointF(x, wave.bottom()));
		}
	}

	if (const auto range = sliceRange(m_activeSlice))
	{
		fill(xOf(shownFrame(range->first)), xOf(shownFrame(range->second)),
			QColor(SliceColor.red(), SliceColor.green(), SliceColor.blue(), 46));
	}
	if (const auto range = selection()) { fill(xOf(range->first), xOf(range->second), QColor(120, 170, 255, 70)); }

	const double laneHeight = wave.height() / 2.;
	paintLane(p, QRectF(0, wave.top(), width(), laneHeight), 0);
	paintLane(p, QRectF(0, wave.top() + laneHeight, width(), laneHeight), 1);
	p.setPen(QColor(0, 0, 0, 120));
	p.drawLine(QPointF(0, wave.center().y()), QPointF(width(), wave.center().y()));
	paintSlices(p);
	paintMarkerStrip(p);
	paintHandles(p);

	p.setPen(QPen(QColor(255, 214, 102), 1));
	p.drawLine(QPointF(xOf(m_cursor), 0), QPointF(xOf(m_cursor), height()));
	if (m_knifeFrame)
	{
		if (m_drag == Drag::Knife)
		{
			const auto [from, to] = std::minmax(m_knifeStart, *m_knifeFrame);
			fill(xOf(from), xOf(to), QColor(SliceColor.red(), SliceColor.green(), SliceColor.blue(), 60));
		}
		p.setPen(QPen(SliceColor, 1, Qt::DashLine));
		p.drawLine(QPointF(xOf(*m_knifeFrame), wave.top()), QPointF(xOf(*m_knifeFrame), wave.bottom()));
	}
	if (m_playhead)
	{
		p.setPen(QPen(Qt::white, 1));
		p.drawLine(QPointF(xOf(*m_playhead), 0), QPointF(xOf(*m_playhead), height()));
	}
}




SampleEditorWindow::SampleEditorWindow(QWidget* parent) :
	QWidget(parent)
{
	setWindowIcon(embed::getIconPixmap("sample_track"));
	setWindowTitle(tr("Sample editor"));
	setFocusPolicy(Qt::StrongFocus);

	const auto button = [this](const QString& text, const char* icon, const QString& toolTip) {
		auto b = new QPushButton(text, this);
		if (icon) { b->setIcon(embed::getIcon(icon)); }
		b->setToolTip(toolTip);
		// Clicking must not take the keyboard shortcuts away from the waveform
		b->setFocusPolicy(Qt::TabFocus);
		return b;
	};

	m_wave = new SampleWaveEditor(this);
	setFocusProxy(m_wave);
	m_scrollBar = new QScrollBar(Qt::Horizontal, this);

	m_playButton = button(tr("Play"), "play", tr("Play the selection or the edited slice, or else the clip from the cursor (Space)"));
	m_cutButton = button(tr("Cut"), "edit_cut", tr("Split the clip at the cursor (S or %1+E)").arg(UI_CTRL_KEY));
	m_knifeButton = button(tr("Knife"), "edit_knife", tr("Slice the sample but keep the clip whole (K).\n"
		"Click to slice, or drag over a section to isolate it. Without the knife, click a slice to edit it: reverse, "
		"gain, speed and pitch then only change that slice.\n"
		"Drag the square on a slice's edge to stretch the audio around it. Right-click an edge to remove it."));
	m_knifeButton->setCheckable(true);
	m_trimButton = button(tr("Trim to selection"), nullptr, tr("Keep only the selected part (T)"));
	m_deleteButton = button(tr("Delete selection"), nullptr, tr("Cut the selected part out of the clip (Delete)"));
	auto reverseButton = button(tr("Reverse"), "flip_x", tr("Play the sample or the edited slice backwards (R)"));
	auto normalizeButton = button(tr("Normalize"), nullptr, tr("Set the gain so the loudest part of the clip reaches 0 dB"));
	auto replaceButton = button(tr("Replace…"), "sample_file", tr("Load another sample into this clip"));
	auto zoomOutButton = button(QStringLiteral("−"), nullptr, tr("Zoom out (-)"));
	auto zoomInButton = button(QStringLiteral("+"), nullptr, tr("Zoom in (+)"));
	auto fitClipButton = button(tr("Clip"), "zoom", tr("Show the clip (F)"));
	auto fitAllButton = button(tr("All"), "zoom", tr("Show the whole sample (A)"));
	m_previousButton = button(QStringLiteral("◀"), nullptr, tr("Edit the previous clip of the track (Page Up)"));
	m_nextButton = button(QStringLiteral("▶"), nullptr, tr("Edit the next clip of the track (Page Down)"));
	for (auto b : {zoomOutButton, zoomInButton, m_previousButton, m_nextButton}) { b->setFixedWidth(28); }

	auto tools = new QHBoxLayout;
	tools->setSpacing(4);
	for (auto b : {m_playButton, m_knifeButton, m_cutButton, m_trimButton, m_deleteButton, reverseButton, normalizeButton, replaceButton})
	{
		tools->addWidget(b);
	}
	tools->addStretch();
	for (auto b : {zoomOutButton, zoomInButton, fitClipButton, fitAllButton, m_previousButton, m_nextButton})
	{
		tools->addWidget(b);
	}

	m_info = new QLabel(this);
	auto snapBox = new QComboBox(this);
	const auto addSnap = [snapBox](const QString& text, double ticks, double milliseconds) {
		snapBox->addItem(text, QPointF(ticks, milliseconds));
	};
	addSnap(tr("Off (single samples)"), 0., 0.);
	snapBox->addItem(tr("Transients"), QStringLiteral("transients"));
	addSnap(tr("1 ms"), 0., 1.);
	addSnap(tr("10 ms"), 0., 10.);
	addSnap(tr("100 ms"), 0., 100.);
	addSnap(tr("Tick"), 1., 0.);
	for (int division : {64, 32, 16, 8, 4}) { addSnap(QString("1/%1").arg(division), DefaultTicksPerBar / double(division), 0.); }
	snapBox->setToolTip(tr("What the cursor, selections, edges and fades snap to. Hold <%1> to disable it for a moment.")
		.arg(UI_ALT_KEY));
	auto zeroCrossings = new QCheckBox(tr("Zero crossings"), this);
	zeroCrossings->setToolTip(tr("Also move to the nearest zero crossing, which avoids clicks at cuts"));
	zeroCrossings->setChecked(ConfigManager::inst()->value("sampleeditor", "zerocrossings", "0").toInt());
	m_wave->setSnapToZeroCrossings(zeroCrossings->isChecked());

	m_sliceBox = new QComboBox(this);
	m_sliceBox->setToolTip(tr("What reverse, normalize, gain, speed and pitch change. Click a slice to edit it, "
		"or press Escape to go back to the whole clip."));
	m_sliceBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);
	m_removeSlicesButton = button(tr("Remove slices"), nullptr, tr("Remove all slices and what was done to them"));

	auto sliceTransientsButton = button(tr("Slice at transients"), nullptr,
		tr("Slice the clip or the edited slice at every hit. The hits are marked above the waveform."));
	m_quantizeButton = button(tr("Quantize"), "quantize",
		tr("Stretch the slices so their edges are on the grid set for snapping, or else on 1/16 notes (%1+U)").arg(UI_CTRL_KEY));
	auto sliceRow = new QHBoxLayout;
	sliceRow->setSpacing(4);
	sliceRow->addWidget(new QLabel(tr("Edit:"), this));
	sliceRow->addWidget(m_sliceBox);
	for (auto b : {sliceTransientsButton, m_quantizeButton, m_removeSlicesButton}) { sliceRow->addWidget(b); }
	sliceRow->addStretch();

	auto infoRow = new QHBoxLayout;
	infoRow->addWidget(m_info, 1);
	infoRow->addWidget(new QLabel(tr("Snap:"), this));
	infoRow->addWidget(snapBox);
	infoRow->addWidget(zeroCrossings);

	const auto doubleBox = [this](double min, double max, int decimals, double step, const QString& suffix) {
		auto box = new QDoubleSpinBox(this);
		box->setRange(min, max);
		box->setDecimals(decimals);
		box->setSingleStep(step);
		box->setSuffix(suffix);
		box->setKeyboardTracking(false);
		return box;
	};
	const auto curveBox = [this] {
		auto box = new QSpinBox(this);
		box->setRange(-100, 100);
		box->setSingleStep(5);
		box->setSuffix(QStringLiteral("%"));
		box->setKeyboardTracking(false);
		box->setToolTip(tr("0% is equal power, positive values are louder and negative values quieter during the fade"));
		return box;
	};
	constexpr double MaxMilliseconds = 1e9;
	m_start = doubleBox(-MaxMilliseconds, MaxMilliseconds, 3, 1., tr(" ms"));
	m_end = doubleBox(-MaxMilliseconds, MaxMilliseconds, 3, 1., tr(" ms"));
	m_length = doubleBox(0., MaxMilliseconds, 3, 1., tr(" ms"));
	m_start->setToolTip(tr("Where in the sample the clip starts"));
	m_end->setToolTip(tr("Where in the sample the clip ends"));
	m_length->setToolTip(tr("Length of the clip. Changing it moves the clip's end."));
	m_fadeIn = doubleBox(0., MaxMilliseconds, 3, 1., tr(" ms"));
	m_fadeOut = doubleBox(0., MaxMilliseconds, 3, 1., tr(" ms"));
	m_fadeInCurve = curveBox();
	m_fadeOutCurve = curveBox();
	m_gain = doubleBox(MinGainDb, MaxGainDb, 1, 0.5, tr(" dB"));
	m_gain->setSpecialValueText(tr("-inf dB"));
	m_speed = doubleBox(MinSpeedPercent, MaxSpeedPercent, 2, 1., QStringLiteral("%"));
	m_speed->setToolTip(tr("Playback speed compared to the original sample. Press %1 to apply.").arg(UI_RETURN_KEY));
	m_pitch = doubleBox(-MaxPitch, MaxPitch, 2, 1., tr(" st"));
	m_pitch->setToolTip(tr("Pitch in semitones, without changing the speed. Press %1 to apply.").arg(UI_RETURN_KEY));
	m_preservePitch = new QCheckBox(tr("Preserve pitch"), this);
	m_preservePitch->setToolTip(tr("Time-stretch when changing the speed. When unchecked the sample is sped up or slowed "
		"down like a turntable, which also changes its pitch."));
	m_preservePitch->setChecked(ConfigManager::inst()->value("ui", "resamplepreservepitch", "1").toInt());
	m_resetSpeedButton = button(tr("Reset"), nullptr, tr("Go back to the original speed and pitch"));

	auto fields = new QGridLayout;
	fields->setHorizontalSpacing(8);
	fields->setVerticalSpacing(4);
	const auto addField = [&](int row, int column, const QString& text, QWidget* widget) {
		auto label = new QLabel(text, this);
		label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		fields->addWidget(label, row, 2 * column);
		fields->addWidget(widget, row, 2 * column + 1);
	};
	addField(0, 0, tr("Start:"), m_start);
	addField(1, 0, tr("End:"), m_end);
	addField(2, 0, tr("Length:"), m_length);
	addField(0, 1, tr("Fade in:"), m_fadeIn);
	addField(1, 1, tr("Fade out:"), m_fadeOut);
	addField(2, 1, tr("Gain:"), m_gain);
	addField(0, 2, tr("Curve:"), m_fadeInCurve);
	addField(1, 2, tr("Curve:"), m_fadeOutCurve);
	addField(0, 3, tr("Speed:"), m_speed);
	addField(1, 3, tr("Pitch:"), m_pitch);
	auto halfSpeedButton = button(QStringLiteral("÷2"), nullptr, tr("Half the speed"));
	auto doubleSpeedButton = button(QStringLiteral("×2"), nullptr, tr("Twice the speed"));
	auto speedButtons = new QHBoxLayout;
	speedButtons->setSpacing(4);
	speedButtons->addWidget(halfSpeedButton);
	speedButtons->addWidget(doubleSpeedButton);
	fields->addLayout(speedButtons, 2, 7);
	connect(halfSpeedButton, &QPushButton::clicked, this, [this] { changeSpeed(m_speed->value() / 200.); });
	connect(doubleSpeedButton, &QPushButton::clicked, this, [this] { changeSpeed(m_speed->value() / 50.); });
	fields->addWidget(m_preservePitch, 0, 8);
	fields->addWidget(m_resetSpeedButton, 1, 8);
	m_followTempo = new QCheckBox(tr("Follow tempo"), this);
	m_followTempo->setToolTip(tr("Stretch the clip whenever the song's tempo changes, so it keeps its length in bars"));
	m_sampleBpm = doubleBox(MinTempo, MaxTempo, 2, 1., tr(" BPM"));
	m_sampleBpm->setToolTip(tr("Tempo of the sample itself. Press %1 to apply.").arg(UI_RETURN_KEY));
	auto tempoRow = new QHBoxLayout;
	tempoRow->setSpacing(4);
	tempoRow->addWidget(m_followTempo);
	tempoRow->addWidget(m_sampleBpm);
	fields->addLayout(tempoRow, 2, 8);
	connect(m_followTempo, &QCheckBox::toggled, this, [this](bool on) {
		if (m_refreshing || !m_clip) { return; }
		// Without a tempo in the file name, assume that the clip fits right now
		const double named = SampleClipView::bpmFromName(m_clip->sampleFile());
		followTempo(!on ? 0. : named > 0. ? named : Engine::getSong()->getTempo() / m_clip->speed());
	});
	connect(m_sampleBpm, &QDoubleSpinBox::editingFinished, this, [this] {
		if (m_refreshing || m_stretching || !m_clip || m_clip->sampleBpm() <= 0.) { return; }
		if (std::abs(m_sampleBpm->value() - m_clip->sampleBpm()) >= 0.0051) { followTempo(m_sampleBpm->value()); }
	});
	for (int column : {1, 3, 5, 7}) { fields->setColumnStretch(column, 1); }

	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(6);
	layout->addLayout(tools);
	layout->addWidget(m_wave, 1);
	layout->addWidget(m_scrollBar);
	layout->addLayout(infoRow);
	layout->addLayout(sliceRow);
	layout->addLayout(fields);

	connect(m_playButton, &QPushButton::clicked, this, &SampleEditorWindow::togglePreview);
	connect(m_knifeButton, &QPushButton::toggled, m_wave, &SampleWaveEditor::setKnifeMode);
	connect(sliceTransientsButton, &QPushButton::clicked, this, &SampleEditorWindow::sliceAtTransients);
	connect(m_quantizeButton, &QPushButton::clicked, this, &SampleEditorWindow::quantizeSlices);
	connect(m_wave, &SampleWaveEditor::edgeWarped, this, &SampleEditorWindow::warpEdge);
	connect(m_removeSlicesButton, &QPushButton::clicked, this, &SampleEditorWindow::removeSlices);
	connect(m_sliceBox, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
		if (!m_refreshing) { m_wave->setActiveSlice(index - 1); }
	});
	connect(m_wave, &SampleWaveEditor::activeSliceChanged, this, &SampleEditorWindow::refresh);
	connect(m_wave, &SampleWaveEditor::sliceRequested, this, &SampleEditorWindow::sliceRange);
	connect(m_wave, &SampleWaveEditor::sliceStretched, this, &SampleEditorWindow::stretchSlice);
	connect(m_wave, &SampleWaveEditor::joinRequested, this, &SampleEditorWindow::joinSlices);
	connect(m_cutButton, &QPushButton::clicked, this, &SampleEditorWindow::cutAtCursor);
	connect(m_trimButton, &QPushButton::clicked, this, &SampleEditorWindow::trimToSelection);
	connect(m_deleteButton, &QPushButton::clicked, this, &SampleEditorWindow::deleteSelection);
	connect(reverseButton, &QPushButton::clicked, this, &SampleEditorWindow::reverse);
	connect(normalizeButton, &QPushButton::clicked, this, &SampleEditorWindow::normalize);
	connect(replaceButton, &QPushButton::clicked, this, [this] {
		if (m_clip && SampleClipView::replaceSample(m_clip)) { setClip(m_clip); }
	});
	connect(zoomOutButton, &QPushButton::clicked, this, [this] { m_wave->zoom(0.5, m_wave->width() / 2.); });
	connect(zoomInButton, &QPushButton::clicked, this, [this] { m_wave->zoom(2., m_wave->width() / 2.); });
	connect(fitClipButton, &QPushButton::clicked, this, [this] { m_wave->showRange(m_wave->clipStart(), m_wave->clipEnd()); });
	connect(fitAllButton, &QPushButton::clicked, this, [this] { m_wave->showRange(0., m_wave->sampleFrames()); });
	connect(m_previousButton, &QPushButton::clicked, this, [this] { showNeighbor(-1); });
	connect(m_nextButton, &QPushButton::clicked, this, [this] { showNeighbor(1); });

	const auto applySnap = [this, snapBox] {
		const auto snap = snapBox->currentData().toPointF();
		m_wave->setSnap({snap.x(), snap.y(), snapBox->currentData().toString() == QStringLiteral("transients")});
	};
	connect(snapBox, qOverload<int>(&QComboBox::currentIndexChanged), this, [applySnap](int index) {
		ConfigManager::inst()->setValue("sampleeditor", "snapmode", QString::number(index));
		applySnap();
	});
	snapBox->setCurrentIndex(std::clamp(ConfigManager::inst()->value("sampleeditor", "snapmode", "0").toInt(), 0, snapBox->count() - 1));
	applySnap();
	connect(zeroCrossings, &QCheckBox::toggled, this, [this](bool on) {
		ConfigManager::inst()->setValue("sampleeditor", "zerocrossings", QString::number(on));
		m_wave->setSnapToZeroCrossings(on);
	});

	connect(m_wave, &SampleWaveEditor::viewChanged, this, &SampleEditorWindow::updateScrollBar);
	connect(m_wave, &SampleWaveEditor::cursorChanged, this, &SampleEditorWindow::updateInfo);
	connect(m_wave, &SampleWaveEditor::editStarted, this, [this] { checkPoint(); });
	connect(m_scrollBar, &QScrollBar::valueChanged, this, [this](int value) { m_wave->setViewStart(value); });

	// Fields only write back what the user changed, so the rounding for display never gets into the clip
	const auto ticksOf = [this](double milliseconds) {
		return milliseconds / 1000. * m_clip->sample().sampleRate() / m_wave->framesPerTick();
	};
	const auto onEdit = [this](QDoubleSpinBox* box, auto apply) {
		connect(box, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, box, apply](double value) {
			if (m_refreshing || !m_clip) { return; }
			if (box != m_gain || m_wave->activeSlice() < 0) { checkPoint(box); }
			apply(value);
			refresh();
		});
	};
	onEdit(m_start, [=, this](double ms) {
		const double frame = 1. / m_wave->framesPerTick();
		m_clip->setContentRange(std::min(ticksOf(ms), m_clip->contentEnd() - frame), m_clip->contentEnd());
	});
	onEdit(m_end, [=, this](double ms) { m_clip->setContentRange(m_clip->contentStart(), ticksOf(ms)); });
	onEdit(m_length, [=, this](double ms) {
		m_clip->setContentRange(m_clip->contentStart(), m_clip->contentStart() + ticksOf(ms));
	});
	onEdit(m_fadeIn, [=, this](double ms) { m_clip->setFadeInTicks(ticksOf(ms)); });
	onEdit(m_fadeOut, [=, this](double ms) { m_clip->setFadeOutTicks(ticksOf(ms)); });
	onEdit(m_gain, [this](double db) {
		const float gain = db <= MinGainDb ? 0.f : dbfsToAmp(static_cast<float>(db));
		if (const int slice = m_wave->activeSlice(); slice >= 0)
		{
			auto edit = m_clip->sliceEdit(slice);
			edit.gain = gain;
			editActiveSlice(edit, m_gain);
		}
		else { m_clip->setGain(gain); }
	});
	const auto onCurveEdit = [this](QSpinBox* box, void (SampleClip::*set)(float)) {
		connect(box, qOverload<int>(&QSpinBox::valueChanged), this, [this, box, set](int value) {
			if (m_refreshing || !m_clip) { return; }
			checkPoint(box);
			(m_clip->*set)(value / 100.f);
		});
	};
	onCurveEdit(m_fadeInCurve, &SampleClip::setFadeInCurve);
	onCurveEdit(m_fadeOutCurve, &SampleClip::setFadeOutCurve);

	// Stretching takes a while, so wait until the value is complete
	connect(m_speed, &QDoubleSpinBox::editingFinished, this, [this] { applySpeedAndPitch(true); });
	connect(m_pitch, &QDoubleSpinBox::editingFinished, this, [this] { applySpeedAndPitch(false); });
	connect(m_resetSpeedButton, &QPushButton::clicked, this, [this] { setSpeedAndPitch(1., 0.); });
	connect(m_preservePitch, &QCheckBox::toggled, this, [](bool on) {
		ConfigManager::inst()->setValue("ui", "resamplepreservepitch", QString::number(on));
	});

	m_previewTimer.setInterval(30);
	connect(&m_previewTimer, &QTimer::timeout, this, &SampleEditorWindow::updatePlayhead);
	connect(Engine::getSong(), &Song::tempoChanged, this, &SampleEditorWindow::refresh, Qt::QueuedConnection);

	refresh();
}




SampleEditorWindow::~SampleEditorWindow()
{
	stopPreview();
}




SampleEditorWindow* SampleEditorWindow::open(SampleClip* clip)
{
	static auto instance = QPointer<SampleEditorWindow>{};
	if (!clip || !getGUI() || !getGUI()->mainWindow()) { return nullptr; }
	const bool isNew = !instance;
	if (isNew)
	{
		instance = new SampleEditorWindow;
		getGUI()->mainWindow()->addWindowedWidget(instance);
	}
	auto subWindow = instance->parentWidget();
	subWindow->show();
	instance->show();
	subWindow->raise();
	if (auto mdiWindow = qobject_cast<QMdiSubWindow*>(subWindow); mdiWindow && mdiWindow->mdiArea())
	{
		mdiWindow->mdiArea()->setActiveSubWindow(mdiWindow);
	}
	// After showing it, so the clip is fitted into the final size
	instance->setClip(clip);
	instance->m_wave->setFocus();
	return instance;
}




void SampleEditorWindow::setClip(SampleClip* clip)
{
	stopPreview();
	if (m_clip) { m_clip->disconnect(this); }
	m_clip = clip;
	m_track = clip ? clip->getTrack() : nullptr;
	m_checkPointField = nullptr;
	if (clip)
	{
		connect(clip, &SampleClip::sampleChanged, this, &SampleEditorWindow::refresh);
		connect(clip, &SampleClip::wasReversed, this, &SampleEditorWindow::refresh);
		connect(clip, &Clip::lengthChanged, this, &SampleEditorWindow::refresh);
		connect(clip, &Clip::positionChanged, this, &SampleEditorWindow::refresh);
		connect(clip, &Model::dataChanged, this, &SampleEditorWindow::refresh);
		connect(clip, &Clip::destroyedClip, this, &SampleEditorWindow::clipDestroyed);
	}
	m_wave->setClip(clip);
	refresh();
}




void SampleEditorWindow::clipDestroyed()
{
	stopPreview();
	m_clip = nullptr;
	m_wave->setClip(nullptr);
	// Undo deletes the clips of a track before it adds them again
	QTimer::singleShot(0, this, &SampleEditorWindow::findReplacement);
}




void SampleEditorWindow::findReplacement()
{
	if (m_clip) { return; }
	if (m_track)
	{
		for (auto clip : m_track->getClips())
		{
			auto candidate = dynamic_cast<SampleClip*>(clip);
			if (candidate && candidate->sampleFile() == m_lastFile && candidate->sample().sampleSize() > 0
				&& candidate->startPosition() <= m_lastPosition && candidate->endPosition() > m_lastPosition)
			{
				setClip(candidate);
				return;
			}
		}
	}
	refresh();
	closeWindow();
}




void SampleEditorWindow::closeWindow()
{
	if (auto subWindow = qobject_cast<QMdiSubWindow*>(parentWidget())) { subWindow->hide(); }
	else { hide(); }
}




void SampleEditorWindow::refresh()
{
	if (m_refreshing) { return; }
	m_refreshing = true;

	const bool editable = m_clip && m_clip->sample().sampleSize() > 0;
	setEnabled(editable);
	m_wave->syncWithClip();
	if (editable)
	{
		m_lastPosition = m_clip->startPosition();
		m_lastFile = m_clip->sampleFile();
		const QString name = m_clip->name().isEmpty() ? PathUtil::cleanName(m_clip->sampleFile()) : m_clip->name();
		setWindowTitle(name.isEmpty() ? tr("Sample editor") : tr("Sample editor - %1").arg(name));

		const double msPerTick = m_wave->framesPerTick() * 1000. / m_clip->sample().sampleRate();
		m_start->setValue(m_clip->contentStart() * msPerTick);
		m_end->setValue(m_clip->contentEnd() * msPerTick);
		m_length->setValue((m_clip->contentEnd() - m_clip->contentStart()) * msPerTick);
		m_fadeIn->setValue(m_clip->fadeInTicks() * msPerTick);
		m_fadeOut->setValue(m_clip->fadeOutTicks() * msPerTick);
		m_fadeInCurve->setValue(static_cast<int>(std::lround(m_clip->fadeInCurve() * 100.f)));
		m_fadeOutCurve->setValue(static_cast<int>(std::lround(m_clip->fadeOutCurve() * 100.f)));
		m_followTempo->setChecked(m_clip->sampleBpm() > 0.);
		m_sampleBpm->setEnabled(m_clip->sampleBpm() > 0.);
		m_sampleBpm->setValue(m_clip->sampleBpm() > 0. ? m_clip->sampleBpm() : Engine::getSong()->getTempo() / m_clip->speed());
		const int slice = m_wave->activeSlice();
		const auto edit = slice >= 0 ? m_clip->sliceEdit(slice)
			: SampleClip::SliceEdit{m_clip->speed(), m_clip->pitch(), m_clip->gain(), false};
		m_gain->setValue(edit.gain <= dbfsToAmp(MinGainDb) ? MinGainDb : ampToDbfs(edit.gain));
		m_speed->setValue(edit.speed * 100.);
		m_pitch->setValue(edit.pitch);
		m_resetSpeedButton->setEnabled(std::abs(edit.speed - 1.) > 1e-4 || std::abs(edit.pitch) > 5e-3);

		// Clips in patterns always are as long as the pattern
		const bool resizable = m_clip->manuallyResizable();
		for (auto box : {m_start, m_end, m_length}) { box->setEnabled(resizable); }
	}
	updateSliceBox();
	m_previousButton->setEnabled(neighbor(-1) != nullptr);
	m_nextButton->setEnabled(neighbor(1) != nullptr);
	updateInfo();
	updateScrollBar();
	m_refreshing = false;
}




void SampleEditorWindow::updateInfo()
{
	const bool resizable = m_clip && m_clip->manuallyResizable();
	const auto range = m_wave->selection();
	const double cursor = m_wave->cursorFrame();
	m_cutButton->setEnabled(resizable && cursor > m_wave->clipStart() && cursor < m_wave->clipEnd());
	m_trimButton->setEnabled(resizable && range);
	m_deleteButton->setEnabled(resizable && range
		&& range->first < m_wave->clipEnd() && range->second > m_wave->clipStart());
	if (!m_clip)
	{
		m_info->clear();
		return;
	}

	const double rate = m_clip->sample().sampleRate();
	const auto time = [rate](double frames) { return QString("%1 ms").arg(frames * 1000. / rate, 0, 'f', 3); };
	if (range)
	{
		const double length = range->second - range->first;
		m_info->setText(tr("Selection: %1 – %2 (%3, %4 samples)")
			.arg(time(range->first), time(range->second), time(length)).arg(std::lround(length)));
	}
	else { m_info->setText(tr("Cursor: %1 (sample %2)").arg(time(cursor)).arg(std::lround(cursor))); }
}




void SampleEditorWindow::updateScrollBar()
{
	const auto blocker = QSignalBlocker(m_scrollBar);
	const auto [first, last] = m_wave->scrollRange();
	const double page = m_wave->width() * m_wave->framesPerPixel();
	m_scrollBar->setRange(static_cast<int>(std::floor(first)), static_cast<int>(std::ceil(std::max(first, last - page))));
	m_scrollBar->setPageStep(std::max(1, static_cast<int>(page)));
	m_scrollBar->setSingleStep(std::max(1, static_cast<int>(page / 20)));
	m_scrollBar->setValue(static_cast<int>(std::lround(m_wave->viewStart())));
}




void SampleEditorWindow::checkPoint(const QObject* field)
{
	if (!m_clip) { return; }
	const bool sameEdit = field && field == m_checkPointField && m_checkPointTimer.isValid() && m_checkPointTimer.elapsed() < 600;
	if (!sameEdit) { m_clip->addJournalCheckPoint(); }
	m_checkPointField = field;
	m_checkPointTimer.restart();
}




void SampleEditorWindow::cutOut(double from, double to)
{
	if (!m_clip || !m_clip->manuallyResizable()) { return; }
	stopPreview();
	auto track = m_clip->getTrack();
	// A cut adds a clip, so undo has to restore the track
	track->addJournalCheckPoint();
	{
		JournallingGuard trackGuard(track, false);
		const double ticks = m_wave->framesPerTick();
		m_clip->cutContent(from / ticks, to / ticks);
	}
	m_checkPointField = nullptr;
	m_wave->clearSelection();
	refresh();
}




void SampleEditorWindow::cutAtCursor()
{
	const double cursor = m_wave->cursorFrame();
	if (cursor <= m_wave->clipStart() || cursor >= m_wave->clipEnd()) { return; }
	cutOut(cursor, cursor);
}




void SampleEditorWindow::deleteSelection()
{
	const auto range = m_wave->selection();
	if (!range) { return; }
	const double from = std::max(range->first, m_wave->clipStart());
	const double to = std::min(range->second, m_wave->clipEnd());
	// Deleting the whole clip is left to the Song Editor
	if (from >= to || (from <= m_wave->clipStart() && to >= m_wave->clipEnd())) { return; }
	cutOut(from, to);
}




void SampleEditorWindow::trimToSelection()
{
	const auto range = m_wave->selection();
	if (!range || !m_clip || !m_clip->manuallyResizable()) { return; }
	checkPoint();
	const double ticks = m_wave->framesPerTick();
	m_clip->setContentRange(range->first / ticks, range->second / ticks);
	m_wave->clearSelection();
}




void SampleEditorWindow::reverse()
{
	if (!m_clip) { return; }
	stopPreview();
	if (const int slice = m_wave->activeSlice(); slice >= 0)
	{
		auto edit = m_clip->sliceEdit(slice);
		edit.reversed = !edit.reversed;
		editActiveSlice(edit);
		return;
	}
	checkPoint();
	m_clip->reverse();
	// Keep the cursor and selection on the same audio
	const double frames = m_wave->sampleFrames();
	const auto range = m_wave->selection();
	m_wave->setCursorFrame(frames - m_wave->cursorFrame());
	if (range) { m_wave->setSelection(frames - range->second, frames - range->first); }
	m_wave->setViewStart(frames - m_wave->viewStart() - m_wave->width() * m_wave->framesPerPixel());
}




void SampleEditorWindow::normalize()
{
	if (!m_clip) { return; }
	if (const auto range = m_wave->sliceRange(m_wave->activeSlice()))
	{
		const float peak = m_wave->peakLevel(range->first, range->second) * m_clip->gain();
		if (peak <= 1e-6f) { return; }
		auto edit = m_clip->sliceEdit(m_wave->activeSlice());
		edit.gain /= peak;
		editActiveSlice(edit);
		return;
	}
	checkPoint();
	m_clip->normalize();
}




void SampleEditorWindow::sliceRange(double from, double to)
{
	if (!m_clip) { return; }
	if (from > to) { std::swap(from, to); }
	const auto edges = m_clip->sliceEdges();
	const auto isNew = [&](double frame) {
		return frame >= 1. && frame <= m_wave->sampleFrames() - 1. && std::find(edges.begin(), edges.end(), frame) == edges.end();
	};
	if (isNew(from) || isNew(to))
	{
		stopPreview();
		checkPoint();
		// From the right, so the first slice can't move the second one
		m_clip->slice(to);
		if (from != to) { m_clip->slice(from); }
	}
	m_wave->clearSelection();
	// A dragged out section most likely is what should be edited next
	m_wave->setActiveSlice(from != to ? m_wave->sliceAt((from + to) / 2.) : -1);
	refresh();
}




void SampleEditorWindow::stretchSlice(int index, double newLength)
{
	const auto range = m_wave->sliceRange(index);
	if (!range || newLength < 1.) { return; }
	m_wave->setActiveSlice(index);
	const auto edit = m_clip->sliceEdit(index);
	const double speed = std::clamp(edit.speed * (range->second - range->first) / newLength,
		MinSpeedPercent / 100., MaxSpeedPercent / 100.);
	setSpeedAndPitch(speed, m_preservePitch->isChecked() ? edit.pitch : edit.pitch + 12. * std::log2(speed / edit.speed));
}




void SampleEditorWindow::joinSlices(int index)
{
	if (!m_clip || index < 0 || index + 1 >= m_clip->sliceCount()) { return; }
	stopPreview();
	checkPoint();
	m_clip->joinSlices(index);
	m_wave->setActiveSlice(-1);
	refresh();
}




void SampleEditorWindow::removeSlices()
{
	if (!m_clip || m_clip->sliceCount() == 0) { return; }
	stopPreview();
	checkPoint();
	m_clip->clearSlices();
	m_wave->setActiveSlice(-1);
	refresh();
}




void SampleEditorWindow::followTempo(double bpm)
{
	runClipEdit([&](const auto& progress) { m_clip->followTempo(bpm, progress); });
}




void SampleEditorWindow::warpTo(const std::vector<double>& edges)
{
	if (!m_clip || edges == m_clip->sliceEdges()) { return; }
	runClipEdit([&](const auto& progress) { m_clip->warpSlices(edges, m_preservePitch->isChecked(), progress); });
}




void SampleEditorWindow::warpEdge(int index, double frame)
{
	if (!m_clip || index < 0 || index + 1 >= m_clip->sliceCount()) { return; }
	auto edges = m_clip->sliceEdges();
	edges[index + 1] = frame;
	warpTo(edges);
}




void SampleEditorWindow::sliceAtTransients()
{
	if (!m_clip) { return; }
	const auto [from, to] = m_wave->sliceRange(m_wave->activeSlice())
		.value_or(std::pair{m_wave->clipStart(), m_wave->clipEnd()});
	const auto edges = m_clip->sliceEdges();
	// Hits right next to an edge already have their slice
	const double minDistance = m_clip->sample().sampleRate() * 0.01;
	std::vector<double> frames;
	for (const double transient : m_wave->transients())
	{
		const bool nearEdge = std::any_of(edges.begin(), edges.end(),
			[&](double edge) { return std::abs(edge - transient) < minDistance; });
		if (transient > from + minDistance && transient < to - minDistance && !nearEdge) { frames.push_back(transient); }
	}
	if (frames.empty()) { return; }
	stopPreview();
	checkPoint();
	m_clip->slice(frames);
	m_wave->setActiveSlice(-1);
	refresh();
}




void SampleEditorWindow::quantizeSlices()
{
	if (!m_clip || m_clip->sliceCount() < 2) { return; }
	const double grid = m_wave->snap().ticks > 0. ? m_wave->snap().ticks : DefaultTicksPerBar / 16.;
	const auto old = m_clip->sliceEdges();
	auto edges = old;
	const double slowest = MinSpeedPercent / 100.;
	const double fastest = MaxSpeedPercent / 100.;
	for (std::size_t i = 1; i + 1 < edges.size(); ++i)
	{
		const auto sourceLength = [&](std::size_t slice) {
			return (old[slice + 1] - old[slice]) * m_clip->sliceEdit(static_cast<int>(slice)).speed;
		};
		const auto fits = [&](double edge) {
			const double left = edge - edges[i - 1];
			const double right = old[i + 1] - edge;
			return left >= sourceLength(i - 1) / fastest + 1. && left <= sourceLength(i - 1) / slowest
				&& right >= sourceLength(i) / fastest + 1. && right <= sourceLength(i) / slowest;
		};
		// Edges that would land on top of each other stay where they are
		const double target = std::round(m_wave->nearestGridPoint(old[i], grid));
		if (fits(target)) { edges[i] = target; }
	}
	warpTo(edges);
}




void SampleEditorWindow::editActiveSlice(const SampleClip::SliceEdit& edit, const QObject* field)
{
	const int slice = m_wave->activeSlice();
	if (slice < 0) { return; }
	runClipEdit([&](const auto& progress) { m_clip->editSlice(slice, edit, progress); }, field);
}




void SampleEditorWindow::runClipEdit(const std::function<void(const std::function<void(float)>&)>& edit, const QObject* field)
{
	if (!m_clip || m_stretching) { return; }
	m_stretching = true;
	stopPreview();

	QProgressDialog progress(tr("Stretching…"), QString(), 0, 1000, this);
	progress.setWindowTitle(tr("Sample editor"));
	progress.setWindowModality(Qt::ApplicationModal);
	progress.setMinimumDuration(500);

	checkPoint(field);
	edit([&progress](float done) { progress.setValue(static_cast<int>(done * progress.maximum())); });
	progress.reset();
	m_stretching = false;
	refresh();
}




void SampleEditorWindow::updateSliceBox()
{
	const int count = m_clip ? m_clip->sliceCount() : 0;
	if (m_sliceBox->count() != count + 1)
	{
		const auto blocker = QSignalBlocker(m_sliceBox);
		m_sliceBox->clear();
		m_sliceBox->addItem(tr("Whole clip"));
		for (int i = 1; i <= count; ++i) { m_sliceBox->addItem(tr("Slice %1").arg(i)); }
	}
	const auto blocker = QSignalBlocker(m_sliceBox);
	m_sliceBox->setCurrentIndex(m_wave->activeSlice() + 1);
	m_sliceBox->setEnabled(count > 0);
	m_removeSlicesButton->setEnabled(count > 0);
	m_quantizeButton->setEnabled(count > 1);
}




void SampleEditorWindow::applySpeedAndPitch(bool speedChanged)
{
	if (m_refreshing || m_stretching || !m_clip) { return; }
	// Leaving a field without changing it also ends up here
	const auto box = speedChanged ? m_speed : m_pitch;
	const int slice = m_wave->activeSlice();
	const double oldSpeed = slice >= 0 ? m_clip->sliceEdit(slice).speed : m_clip->speed();
	const double oldPitch = slice >= 0 ? m_clip->sliceEdit(slice).pitch : m_clip->pitch();
	const double current = speedChanged ? oldSpeed * 100. : oldPitch;
	if (std::abs(box->value() - current) < 0.0051) { return; }

	if (!speedChanged) { setSpeedAndPitch(oldSpeed, m_pitch->value()); }
	else { changeSpeed(m_speed->value() / 100.); }
}




void SampleEditorWindow::changeSpeed(double speed)
{
	if (!m_clip) { return; }
	const int slice = m_wave->activeSlice();
	const double oldSpeed = slice >= 0 ? m_clip->sliceEdit(slice).speed : m_clip->speed();
	const double oldPitch = slice >= 0 ? m_clip->sliceEdit(slice).pitch : m_clip->pitch();
	speed = std::clamp(speed, MinSpeedPercent / 100., MaxSpeedPercent / 100.);
	setSpeedAndPitch(speed, m_preservePitch->isChecked() ? oldPitch : oldPitch + 12. * std::log2(speed / oldSpeed));
}




void SampleEditorWindow::setSpeedAndPitch(double speed, double semitones)
{
	if (!m_clip || m_stretching) { return; }
	if (const int slice = m_wave->activeSlice(); slice >= 0)
	{
		auto edit = m_clip->sliceEdit(slice);
		edit.speed = speed;
		edit.pitch = semitones;
		editActiveSlice(edit);
		return;
	}
	m_stretching = true;
	stopPreview();

	QProgressDialog progress(tr("Time-stretching %1…").arg(PathUtil::cleanName(m_clip->sampleFile())), QString(), 0, 1000, this);
	progress.setWindowTitle(tr("Sample editor"));
	progress.setWindowModality(Qt::ApplicationModal);
	progress.setMinimumDuration(500);

	checkPoint();
	m_clip->setSpeedAndPitch(speed, semitones, [&progress](float done) {
		progress.setValue(static_cast<int>(done * progress.maximum()));
	});
	progress.reset();
	m_stretching = false;
	refresh();
}




SampleClip* SampleEditorWindow::neighbor(int direction) const
{
	if (!m_clip || !m_track) { return nullptr; }
	SampleClip* best = nullptr;
	for (auto clip : m_track->getClips())
	{
		auto candidate = dynamic_cast<SampleClip*>(clip);
		if (!candidate || candidate == m_clip || candidate->sample().sampleSize() == 0) { continue; }
		const int distance = (candidate->startPosition() - m_clip->startPosition()) * direction;
		if (distance > 0 && (!best || distance < (best->startPosition() - m_clip->startPosition()) * direction))
		{
			best = candidate;
		}
	}
	return best;
}




void SampleEditorWindow::showNeighbor(int direction)
{
	if (auto clip = neighbor(direction)) { setClip(clip); }
}




void SampleEditorWindow::togglePreview()
{
	if (m_preview)
	{
		stopPreview();
		return;
	}
	if (!m_clip || m_clip->sample().sampleSize() == 0) { return; }

	const double clipStart = m_wave->clipStart();
	const double clipEnd = m_wave->clipEnd();
	const double cursor = m_wave->cursorFrame();
	double from = cursor >= clipStart && cursor < clipEnd ? cursor : clipStart;
	double to = clipEnd;
	bool rendered = true;
	const auto selected = m_wave->selection();
	if (const auto range = selected ? selected : m_wave->sliceRange(m_wave->activeSlice()))
	{
		from = std::max(range->first, clipStart);
		to = std::min(range->second, clipEnd);
		if (from >= to)
		{
			// Outside of the clip, so there are no fades to hear
			std::tie(from, to) = *range;
			rendered = false;
		}
	}

	std::unique_ptr<Sample> sample;
	double sampleOrigin = 0.;
	if (rendered)
	{
		sample = std::make_unique<Sample>(m_clip->renderClipBuffer());
		sampleOrigin = std::max(0., std::round(clipStart));
	}
	else { sample = std::make_unique<Sample>(m_clip->sample()); }

	const auto size = static_cast<int>(sample->sampleSize());
	const int first = std::clamp(static_cast<int>(std::lround(from - sampleOrigin)), 0, size);
	const int last = std::clamp(static_cast<int>(std::lround(to - sampleOrigin)), first, size);
	if (first == last) { return; }
	sample->setAllPointFrames(first, last, first, last);

	// The handle owns the sample. We remove the handle, so it must not disappear on its own.
	auto handle = new SamplePlayHandle(sample.release());
	handle->setDoneMayReturnTrue(false);
	if (!Engine::audioEngine()->addPlayHandle(handle)) { return; }
	m_preview = handle;
	m_previewStart = first + sampleOrigin;
	m_playButton->setText(tr("Stop"));
	m_playButton->setIcon(embed::getIcon("stop"));
	m_previewTimer.start();
}




void SampleEditorWindow::stopPreview()
{
	if (!m_preview) { return; }
	m_previewTimer.stop();
	if (auto engine = Engine::audioEngine()) { engine->removePlayHandle(m_preview); }
	m_preview = nullptr;
	m_wave->setPlayhead(std::nullopt);
	m_playButton->setText(tr("Play"));
	m_playButton->setIcon(embed::getIcon("play"));
}




void SampleEditorWindow::updatePlayhead()
{
	if (!m_preview || !m_clip) { return; }
	if (m_preview->framesDone() >= m_preview->totalFrames())
	{
		stopPreview();
		return;
	}
	const double ratio = static_cast<double>(m_clip->sample().sampleRate()) / Engine::audioEngine()->outputSampleRate();
	m_wave->setPlayhead(m_previewStart + m_preview->framesDone() * ratio);
}




void SampleEditorWindow::hideEvent(QHideEvent* event)
{
	stopPreview();
	QWidget::hideEvent(event);
}




bool SampleEditorWindow::event(QEvent* event)
{
	// While the editor has the focus, its shortcuts win over those of the main window (like Export)
	if (event->type() == QEvent::ShortcutOverride)
	{
		const auto key = static_cast<QKeyEvent*>(event);
		if (m_clip && key->modifiers() == Qt::ControlModifier
			&& (key->key() == Qt::Key_E || key->key() == Qt::Key_I || key->key() == Qt::Key_U))
		{
			event->accept();
			return true;
		}
	}
	return QWidget::event(event);
}




void SampleEditorWindow::keyPressEvent(QKeyEvent* event)
{
	if (m_clip && event->modifiers() == Qt::ControlModifier)
	{
		const auto cursor = m_wave->cursorFrame();
		switch (event->key())
		{
		case Qt::Key_E: cutAtCursor(); event->accept(); return;
		case Qt::Key_I: sliceRange(cursor, cursor); event->accept(); return;
		case Qt::Key_U: quantizeSlices(); event->accept(); return;
		default: break;
		}
	}
	if (!m_clip || event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
	{
		QWidget::keyPressEvent(event);
		return;
	}
	const double pixel = std::max(1., m_wave->framesPerPixel());
	switch (event->key())
	{
	case Qt::Key_Space: if (!event->isAutoRepeat()) { togglePreview(); } break;
	case Qt::Key_S: cutAtCursor(); break;
	case Qt::Key_K: m_knifeButton->toggle(); break;
	case Qt::Key_R: if (!event->isAutoRepeat()) { reverse(); } break;
	case Qt::Key_T: trimToSelection(); break;
	case Qt::Key_Delete:
	case Qt::Key_Backspace: deleteSelection(); break;
	case Qt::Key_F: m_wave->showRange(m_wave->clipStart(), m_wave->clipEnd()); break;
	case Qt::Key_A: m_wave->showRange(0., m_wave->sampleFrames()); break;
	case Qt::Key_Plus:
	case Qt::Key_Equal: m_wave->zoom(2., m_wave->width() / 2.); break;
	case Qt::Key_Minus: m_wave->zoom(0.5, m_wave->width() / 2.); break;
	case Qt::Key_Left: m_wave->setCursorFrame(std::round(m_wave->cursorFrame() - pixel)); break;
	case Qt::Key_Right: m_wave->setCursorFrame(std::round(m_wave->cursorFrame() + pixel)); break;
	case Qt::Key_Home: m_wave->setCursorFrame(m_wave->clipStart()); break;
	case Qt::Key_End: m_wave->setCursorFrame(m_wave->clipEnd()); break;
	case Qt::Key_PageUp: showNeighbor(-1); break;
	case Qt::Key_PageDown: showNeighbor(1); break;
	case Qt::Key_Escape:
		m_knifeButton->setChecked(false);
		m_wave->clearSelection();
		m_wave->setActiveSlice(-1);
		break;
	default: QWidget::keyPressEvent(event); return;
	}
	event->accept();
}


} // namespace lmms::gui
