/*
 * SampleThumbnail.cpp
 *
 * Copyright (c) 2024 Khoi Dau <casboi86@gmail.com>
 * Copyright (c) 2024 Sotonye Atemie <sakertooth@gmail.com>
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

#include "SampleThumbnail.h"

#include <QFileInfo>
#include <QPainter>

#include "Sample.h"

namespace {
	constexpr auto MaxSampleThumbnailCacheSize = 32;
	constexpr auto AggregationPerZoomStep = 10;
}

namespace lmms {

SampleThumbnail::Thumbnail::Thumbnail(std::vector<Peak> peaks, double samplesPerPeak)
	: m_peaks(std::move(peaks))
	, m_samplesPerPeak(samplesPerPeak)
{
}

SampleThumbnail::Thumbnail::Thumbnail(const float* buffer, size_t size, size_t width)
	: m_peaks(width)
	, m_samplesPerPeak(std::max(static_cast<double>(size) / width, 1.0))
{
	for (auto peakIndex = std::size_t{0}; peakIndex < width; ++peakIndex)
	{
		const auto beginSample = buffer + static_cast<size_t>(std::floor(peakIndex * m_samplesPerPeak));
		const auto endSample = buffer + static_cast<size_t>(std::ceil((peakIndex + 1) * m_samplesPerPeak));
		const auto [min, max] = std::minmax_element(beginSample, endSample);
		m_peaks[peakIndex] = Peak{*min, *max};
	}
}

SampleThumbnail::Thumbnail SampleThumbnail::Thumbnail::zoomOut(float factor) const
{
	assert(factor >= 1 && "Invalid zoom out factor");

	auto peaks = std::vector<Peak>(m_peaks.size() / factor);
	for (auto peakIndex = std::size_t{0}; peakIndex < peaks.size(); ++peakIndex)
	{
		const auto beginAggregationAt = m_peaks.begin() + static_cast<size_t>(std::floor(peakIndex * factor));
		const auto endAggregationAt = m_peaks.begin() + static_cast<size_t>(std::ceil((peakIndex + 1) * factor));
		peaks[peakIndex] = std::accumulate(beginAggregationAt, endAggregationAt, Peak{});
	}

	return Thumbnail{std::move(peaks), m_samplesPerPeak * factor};
}

SampleThumbnail::SampleThumbnail(const Sample& sample, bool useCache)
	: m_buffer(sample.buffer())
{
	auto entry = SampleThumbnailEntry{sample.sampleFile(), QFileInfo{sample.sampleFile()}.lastModified()};
	if (useCache && !entry.filePath.isEmpty())
	{
		const auto it = s_sampleThumbnailCacheMap.find(entry);
		if (it != s_sampleThumbnailCacheMap.end())
		{
			m_thumbnailCache = it->second;
			return;
		}

		if (s_sampleThumbnailCacheMap.size() == MaxSampleThumbnailCacheSize)
		{
			const auto leastUsed = std::min_element(s_sampleThumbnailCacheMap.begin(), s_sampleThumbnailCacheMap.end(),
				[](const auto& a, const auto& b) { return a.second.use_count() < b.second.use_count(); });
			s_sampleThumbnailCacheMap.erase(leastUsed->first);
		}

		s_sampleThumbnailCacheMap[std::move(entry)] = m_thumbnailCache;
	}

	const auto flatBuffer = m_buffer->data()->data();
	const auto flatBufferSize = m_buffer->size() * DEFAULT_CHANNELS;
	m_thumbnailCache->emplace_back(flatBuffer, flatBufferSize, flatBufferSize / AggregationPerZoomStep);

	while (m_thumbnailCache->back().width() >= AggregationPerZoomStep)
	{
		auto zoomedOutThumbnail = m_thumbnailCache->back().zoomOut(AggregationPerZoomStep);
		m_thumbnailCache->emplace_back(std::move(zoomedOutThumbnail));
	}
}

void SampleThumbnail::visualize(VisualizeParameters parameters, QPainter& painter) const
{
	if (!m_buffer || m_buffer->empty() || !m_thumbnailCache) { return; }

	const auto& sampleRect = parameters.sampleRect;
	const auto& viewportRect = parameters.viewportRect.isNull() ? sampleRect : parameters.viewportRect;

	const auto renderRect = sampleRect.intersected(viewportRect);
	if (renderRect.isNull() || sampleRect.width() <= 0) { return; }

	const auto sampleRange = parameters.sampleEnd - parameters.sampleStart;
	if (sampleRange <= 0.0f || sampleRange > 1.0f) { return; }

	const auto rawTargetWidth = std::llround(sampleRect.width() / static_cast<double>(sampleRange));
	const auto targetThumbnailWidth = static_cast<int>(std::clamp<qint64>(rawTargetWidth, 0, std::numeric_limits<int>::max() / 2));
	if (targetThumbnailWidth <= 0) { return; }

	const auto finerThumbnail = std::find_if(m_thumbnailCache->rbegin(), m_thumbnailCache->rend(),
		[&](const auto& thumbnail) { return thumbnail.width() > 0 && static_cast<int>(thumbnail.width()) >= targetThumbnailWidth; });

	const auto useOriginalBuffer = finerThumbnail == m_thumbnailCache->rend();

	painter.save();
	painter.setRenderHint(QPainter::Antialiasing, true);

	const int startOffsetCol = static_cast<int>(std::floor(parameters.sampleStart * targetThumbnailWidth));
	const int endLimitCol = static_cast<int>(std::ceil(parameters.sampleEnd * targetThumbnailWidth));
	const auto thumbnailBeginForward = std::max<int>(
		(renderRect.x() - sampleRect.x()) + startOffsetCol,
		startOffsetCol);
	const auto thumbnailEndForward = std::min<int>(
		(renderRect.x() + renderRect.width() - sampleRect.x()) + startOffsetCol,
		endLimitCol);
	if (thumbnailBeginForward >= thumbnailEndForward)
	{
		painter.restore();
		return;
	}

	const double centerY = renderRect.y() + renderRect.height() * 0.5;
	const double yScale = (renderRect.height() * 0.5) * parameters.amplification;

	if (useOriginalBuffer)
	{
		const std::size_t totalFrames = m_buffer->size();
		const SampleFrame* frames = m_buffer->data();
		const double framesPerPixel = static_cast<double>(totalFrames) / targetThumbnailWidth;

		if (framesPerPixel < 1.0)
		{
			// Sub-frame zoom: draw a crisp connected polyline directly through the audio samples
			const double startCol = std::max(0.0, static_cast<double>(thumbnailBeginForward) - 1.0);
			const double endCol = std::min(static_cast<double>(targetThumbnailWidth), static_cast<double>(thumbnailEndForward) + 1.0);
			const double colToFrameA = parameters.reversed ? (targetThumbnailWidth - endCol) : startCol;
			const double colToFrameB = parameters.reversed ? (targetThumbnailWidth - startCol) : endCol;
			const std::size_t firstFrame = static_cast<std::size_t>(std::clamp(std::floor(colToFrameA * framesPerPixel), 0.0, static_cast<double>(totalFrames - 1)));
			const std::size_t lastFrame = static_cast<std::size_t>(std::clamp(std::ceil(colToFrameB * framesPerPixel), static_cast<double>(firstFrame), static_cast<double>(totalFrames - 1)));

			const auto frameToX = [&](std::size_t frameIdx) -> double {
				const double col = (static_cast<double>(frameIdx) + 0.5) / framesPerPixel;
				const double displayCol = parameters.reversed ? (targetThumbnailWidth - col) : col;
				return sampleRect.x() + displayCol - parameters.sampleStart * targetThumbnailWidth;
			};

			QPolygonF poly;
			poly.reserve(static_cast<int>(lastFrame - firstFrame + 1));
			if (parameters.reversed)
			{
				for (std::size_t f = lastFrame + 1; f-- > firstFrame;)
				{
					const float mono = 0.5f * (frames[f].left() + frames[f].right());
					poly.append(QPointF(frameToX(f), centerY - mono * yScale));
				}
			}
			else
			{
				for (std::size_t f = firstFrame; f <= lastFrame; ++f)
				{
					const float mono = 0.5f * (frames[f].left() + frames[f].right());
					poly.append(QPointF(frameToX(f), centerY - mono * yScale));
				}
			}
			if (poly.size() >= 2)
			{
				painter.drawPolyline(poly);
			}
			else if (poly.size() == 1)
			{
				painter.drawPoint(poly.first());
			}
		}
		else
		{
			// 1..5 frames per pixel: exact min/max from the original stereo frames with gap-free vertical bridges
			const int advanceThumbnailBy = parameters.reversed ? -1 : 1;
			int i = parameters.reversed ? (targetThumbnailWidth - thumbnailBeginForward - 1) : thumbnailBeginForward;
			const int iEnd = parameters.reversed ? (targetThumbnailWidth - thumbnailEndForward - 1) : thumbnailEndForward;

			bool hasPrev = false;
			double prevMinY = centerY;
			double prevMaxY = centerY;

			for (int x = renderRect.x(); x < renderRect.x() + renderRect.width() && i != iEnd; ++x, i += advanceThumbnailBy)
			{
				if (i < 0 || i >= targetThumbnailWidth) { continue; }
				const auto beginFrame = std::clamp<std::size_t>(
					static_cast<std::size_t>(std::floor(i * framesPerPixel)), 0, totalFrames - 1);
				const auto endFrame = std::clamp<std::size_t>(
					static_cast<std::size_t>(std::ceil((i + 1) * framesPerPixel)), beginFrame + 1, totalFrames);

				float minPeak = frames[beginFrame].left();
				float maxPeak = minPeak;
				for (std::size_t f = beginFrame; f < endFrame; ++f)
				{
					minPeak = std::min({minPeak, frames[f].left(), frames[f].right()});
					maxPeak = std::max({maxPeak, frames[f].left(), frames[f].right()});
				}

				double yTop = centerY - maxPeak * yScale;
				double yBot = centerY - minPeak * yScale;
				if (hasPrev)
				{
					if (yBot < prevMinY) { yBot = prevMinY; }
					if (yTop > prevMaxY) { yTop = prevMaxY; }
				}
				painter.drawLine(QPointF(x, yTop), QPointF(x, yBot));
				prevMinY = centerY - maxPeak * yScale;
				prevMaxY = centerY - minPeak * yScale;
				hasPrev = true;
			}
		}

		painter.restore();
		return;
	}

	const auto thumbnailBegin = parameters.reversed ? targetThumbnailWidth - thumbnailBeginForward - 1 : thumbnailBeginForward;
	const auto thumbnailEnd = parameters.reversed ? targetThumbnailWidth - thumbnailEndForward - 1 : thumbnailEndForward;
	const auto advanceThumbnailBy = parameters.reversed ? -1 : 1;

	const auto finerThumbnailWidth = finerThumbnail->width();
	const auto finerThumbnailScaleFactor = static_cast<double>(finerThumbnailWidth) / targetThumbnailWidth;

	for (auto x = renderRect.x(), i = thumbnailBegin; x < renderRect.x() + renderRect.width() && i != thumbnailEnd;
		++x, i += advanceThumbnailBy)
	{
		if (i < 0 || i >= targetThumbnailWidth) { continue; }
		const auto beginIndex = std::clamp<std::size_t>(
			static_cast<std::size_t>(std::floor(i * finerThumbnailScaleFactor)), 0, finerThumbnailWidth - 1);
		const auto endIndex = std::clamp<std::size_t>(
			static_cast<std::size_t>(std::ceil((i + 1) * finerThumbnailScaleFactor)), beginIndex + 1, finerThumbnailWidth);

		const auto beginAggregationAt = finerThumbnail->data() + beginIndex;
		const auto endAggregationAt = finerThumbnail->data() + endIndex;
		const auto peak = std::accumulate(beginAggregationAt, endAggregationAt, Thumbnail::Peak{});

		const auto yMin = centerY - peak.min * yScale;
		const auto yMax = centerY - peak.max * yScale;
		painter.drawLine(QPointF(x, yMin), QPointF(x, yMax));
	}

	painter.restore();
}

} // namespace lmms
