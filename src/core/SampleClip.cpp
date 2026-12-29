/*
 * SampleClip.cpp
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
 
#include "SampleClip.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <tuple>
#include <utility>

#include <QDateTime>
#include <QDomElement>
#include <QFileInfo>

#include "AudioEngine.h"
#include "AudioResampler.h"
#include "PatternStore.h"
#include "PathUtil.h"
#include "SampleClipView.h"
#include "SampleTrack.h"
#include "Song.h"
#include "TimeStretch.h"

namespace lmms
{

std::function<void(float)> SampleClip::s_loadProgress;
std::atomic<bool> SampleClip::s_tempoUpdatesPending = false;

namespace
{

struct EditScope
{
	explicit EditScope(int& depth) : m_depth(depth) { ++m_depth; }
	~EditScope() { --m_depth; }
	EditScope(const EditScope&) = delete;
	EditScope& operator=(const EditScope&) = delete;

private:
	int& m_depth;
};

struct BufferCacheKey
{
	QString path;
	qint64 modified;
	qint64 size;
	double stretchRatio;
	double resampleRatio;

	bool operator<(const BufferCacheKey& other) const
	{
		return std::tie(path, modified, size, stretchRatio, resampleRatio)
			< std::tie(other.path, other.modified, other.size, other.stretchRatio, other.resampleRatio);
	}
};

//! Weak, so the cache never keeps audio alive on its own: an entry lasts as long as some clip uses the buffer
std::map<BufferCacheKey, std::weak_ptr<const SampleBuffer>>& bufferCache()
{
	static auto cache = std::map<BufferCacheKey, std::weak_ptr<const SampleBuffer>>{};
	return cache;
}

std::mutex& bufferCacheMutex()
{
	static auto mutex = std::mutex{};
	return mutex;
}

} // namespace

SampleClip::SampleClip(Track* _track, Sample sample, bool isPlaying):
	Clip(_track),
	m_sample(std::move(sample)),
	m_isPlaying(false),
	m_startFrameOffset(0)
{
	saveJournallingState( false );
	setSampleFile( "" );
	restoreJournallingState();

	// we need to receive bpm-change-events, because then we have to
	// change length of this Clip
	connect(Engine::getSong(), &Song::tempoChanged, this, &SampleClip::tempoChanged, Qt::DirectConnection);
	m_tempoTimer.setSingleShot(true);
	m_tempoTimer.setInterval(200);
	connect(&m_tempoTimer, &QTimer::timeout, this, &SampleClip::updateToTempo);
	connect( Engine::getSong(), SIGNAL(timeSignatureChanged(int,int)),
					this, SLOT(updateLength()));

	//playbutton clicked or space key / on Export Song set isPlaying to false
	connect( Engine::getSong(), SIGNAL(playbackStateChanged()),
			this, SLOT(playbackPositionChanged()), Qt::DirectConnection );
	//care about loops and jumps
	connect(Engine::getSong(), &Song::playbackPositionJumped,
			this, &SampleClip::playbackPositionChanged, Qt::DirectConnection);
	//care about mute Clips
	connect( this, SIGNAL(dataChanged()), this, SLOT(playbackPositionChanged()));
	//care about mute track
	connect( getTrack()->getMutedModel(), SIGNAL(dataChanged()),
			this, SLOT(playbackPositionChanged()), Qt::DirectConnection );
	//care about Clip position
	connect( this, SIGNAL(positionChanged()), this, SLOT(updateTrackClips()));

	updateTrackClips();
}

SampleClip::SampleClip(Track* track)
	: SampleClip(track, Sample(), false)
{
}

SampleClip::SampleClip(const SampleClip& orig) :
	Clip(orig),
	m_sample(std::move(orig.m_sample)),
	m_isPlaying(orig.m_isPlaying),
	m_startFrameOffset(orig.m_startFrameOffset),
	m_fadeIn(orig.m_fadeIn),
	m_fadeOut(orig.m_fadeOut),
	m_trimStart(orig.m_trimStart),
	m_trimEnd(orig.m_trimEnd),
	m_fadeInCurve(orig.m_fadeInCurve),
	m_fadeOutCurve(orig.m_fadeOutCurve),
	m_resampleRatio(orig.m_resampleRatio),
	m_stretchRatio(orig.m_stretchRatio),
	m_fileStamp(orig.m_fileStamp),
	m_sampleBpm(orig.m_sampleBpm),
	m_slices(orig.m_slices),
	m_unslicedBuffer(orig.m_unslicedBuffer)
{
	// we need to receive bpm-change-events, because then we have to
	// change length of this Clip
	connect(Engine::getSong(), &Song::tempoChanged, this, &SampleClip::tempoChanged, Qt::DirectConnection);
	m_tempoTimer.setSingleShot(true);
	m_tempoTimer.setInterval(200);
	connect(&m_tempoTimer, &QTimer::timeout, this, &SampleClip::updateToTempo);
	connect( Engine::getSong(), SIGNAL(timeSignatureChanged(int,int)),
					this, SLOT(updateLength()));

	//playbutton clicked or space key / on Export Song set isPlaying to false
	connect( Engine::getSong(), SIGNAL(playbackStateChanged()),
			this, SLOT(playbackPositionChanged()), Qt::DirectConnection );
	//care about loops and jumps
	connect(Engine::getSong(), &Song::playbackPositionJumped,
			this, &SampleClip::playbackPositionChanged, Qt::DirectConnection);
	//care about mute Clips
	connect( this, SIGNAL(dataChanged()), this, SLOT(playbackPositionChanged()));
	//care about mute track
	connect( getTrack()->getMutedModel(), SIGNAL(dataChanged()),
			this, SLOT(playbackPositionChanged()), Qt::DirectConnection );
	//care about Clip position
	connect( this, SIGNAL(positionChanged()), this, SLOT(updateTrackClips()));

	updateTrackClips();
	if (orig.m_tempoUpdatePending) { scheduleTempoUpdate(); }
}




SampleClip* SampleClip::clone()
{
	// The base constructor already adds the copy to the track, so keep the audio thread out until it is complete
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	return new SampleClip(*this);
}




SampleClip::~SampleClip()
{
	auto sampletrack = dynamic_cast<SampleTrack*>(getTrack());
	if ( sampletrack )
	{
		sampletrack->updateClips();
	}
}




void SampleClip::changeLength( const TimePos & _length )
{
	const auto newLength = std::max(static_cast<int>(_length), 1);
	if (newLength != length()) { m_trimEnd = 0.; }
	Clip::changeLength(newLength);
}



const QString& SampleClip::sampleFile() const
{
	return m_sample.sampleFile();
}

bool SampleClip::hasSampleFileLoaded(const QString & filename) const
{
	return m_sample.sampleFile() == filename;
}

void SampleClip::setSampleBuffer(std::shared_ptr<const SampleBuffer> sb)
{
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		m_sample = Sample(std::move(sb));
	}
	m_slices.clear();
	m_unslicedBuffer.reset();
	m_resampleRatio = 1.0;
	m_stretchRatio = 1.0;
	m_sampleBpm = 0.;
	m_fileStamp = {};
	updateLength();

	emit sampleChanged();

	Engine::getSong()->setModified();
}

void SampleClip::setSampleFile(const QString& sf)
{
	// Remove any prior offset in the clip
	setStartTimeOffset(0);
	if (!sf.isEmpty())
	{
		const auto stamp = fileStamp(sf);
		auto buffer = cachedBuffer(sf, stamp, 1.0, 1.0);
		if (!buffer) { buffer = SampleBuffer::fromFile(sf); }
		{
			const auto guard = Engine::audioEngine()->requestChangesGuard();
			m_sample = Sample(std::move(buffer));
		}
		m_slices.clear();
		m_unslicedBuffer.reset();
		m_fileStamp = stamp;
		m_resampleRatio = 1.0;
		m_stretchRatio = 1.0;
		m_sampleBpm = 0.;
		cacheBuffer();
		updateLength();
	}
	else
	{
		// If there is no sample, make the clip a bar long
		float nom = Engine::getSong()->getTimeSigModel().getNumerator();
		float den = Engine::getSong()->getTimeSigModel().getDenominator();
		changeLength(DefaultTicksPerBar * (nom / den));
	}

	emit sampleChanged();
	emit playbackPositionChanged();
}




void SampleClip::toggleRecord()
{
	m_recordModel.setValue( !m_recordModel.value() );
	emit dataChanged();
}




void SampleClip::playbackPositionChanged()
{
	Engine::audioEngine()->removePlayHandlesOfTypes( getTrack(), PlayHandle::Type::SamplePlayHandle );
	if (auto* st = dynamic_cast<SampleTrack*>(getTrack()))
	{
		st->setPlayingClips( false );
	}
}




void SampleClip::updateTrackClips()
{
	auto sampletrack = dynamic_cast<SampleTrack*>(getTrack());
	if( sampletrack)
	{
		sampletrack->updateClips();
	}
}




bool SampleClip::isPlaying() const
{
	return m_isPlaying;
}




void SampleClip::setIsPlaying(bool isPlaying)
{
	m_isPlaying = isPlaying;
}




void SampleClip::beginLiveRecording(sample_rate_t sampleRate)
{
	m_liveRecording = true;
	m_liveRecordedFrames = 0;
	m_liveSampleRate = sampleRate > 0 ? sampleRate : Engine::audioEngine()->outputSampleRate();
	m_livePeaks.clear();
	setAutoResize(true);
	setStartTimeOffset(0);
	changeLength(1);
	emit liveRecordingUpdated();
}

void SampleClip::appendLivePeaks(const LivePeak* peaks, std::size_t count, f_cnt_t totalFrames)
{
	if (!m_liveRecording) { return; }
	if (peaks && count > 0)
	{
		m_livePeaks.insert(m_livePeaks.end(), peaks, peaks + count);
	}
	m_liveRecordedFrames = totalFrames;
	const auto framesPerTick = Engine::framesPerTick(m_liveSampleRate);
	if (framesPerTick > 0)
	{
		const int ticks = std::max(1, static_cast<int>(m_liveRecordedFrames / framesPerTick));
		if (ticks != length())
		{
			changeLength(ticks);
		}
	}
	emit liveRecordingUpdated();
}

void SampleClip::finishLiveRecording()
{
	if (!m_liveRecording) { return; }
	m_liveRecording = false;
	m_livePeaks.clear();
	m_liveRecordedFrames = 0;
	emit liveRecordingUpdated();
}

void SampleClip::updateLength()
{
	// If the clip has already been manually resized, don't automatically resize it.
	if (getAutoResize())
	{
		if (m_liveRecording)
		{
			const auto framesPerTick = Engine::framesPerTick(m_liveSampleRate);
			if (framesPerTick > 0)
			{
				changeLength(std::max(1, static_cast<int>(m_liveRecordedFrames / framesPerTick)));
			}
			emit liveRecordingUpdated();
			return;
		}
		if (getTrack()->trackContainer() == Engine::patternStore())
		{
			changeLength(TimePos::ticksPerBar() * Engine::patternStore()->lengthOfPattern(getTrack()->getClipNum(this)));
			return;
		}
		changeLength(sampleLength());
		setStartTimeOffset(0);
	}

	emit sampleChanged();
}


void SampleClip::tempoChanged()
{
	if (m_sampleBpm > 0.)
	{
		// Keep everything in ticks as it is, the audio gets stretched to fit
		scheduleTempoUpdate();
		return;
	}
	Clip::setStartTimeOffset(std::round(1.0f * m_startFrameOffset / Engine::framesPerTick()));
	updateLength();
	emit sampleChanged();
}

void SampleClip::setStartTimeOffset(const TimePos& startTimeOffset)
{
	if (startTimeOffset != this->startTimeOffset()) { m_trimStart = 0.; }
	m_startFrameOffset = startTimeOffset * Engine::framesPerTick();
	Clip::setStartTimeOffset(startTimeOffset);
}


TimePos SampleClip::sampleLength() const
{
	return static_cast<int>(m_sample.sampleSize() / Engine::framesPerTick(m_sample.sampleRate()));
}


std::pair<tick_t, tick_t> SampleClip::slipOffsetBounds() const
{
	const tick_t current = startTimeOffset().getTicks();
	const tick_t clipLen = length().getTicks();
	const tick_t sampleLen = sampleLength().getTicks();
	if (m_sample.sampleSize() == 0 || clipLen <= 0 || sampleLen <= 0)
	{
		return {current, current};
	}

	const tick_t baseMin = std::min<tick_t>(0, clipLen - sampleLen);
	const tick_t baseMax = std::max<tick_t>(0, clipLen - sampleLen);
	return {std::min(baseMin, current), std::max(baseMax, current)};
}


bool SampleClip::slipStartTimeOffset(tick_t deltaTicks)
{
	if (deltaTicks == 0) { return false; }

	const auto [minOff, maxOff] = slipOffsetBounds();
	const tick_t current = startTimeOffset().getTicks();
	const tick_t clamped = std::clamp<tick_t>(current + deltaTicks, minOff, maxOff);
	if (clamped == current) { return false; }

	setAutoResize(false);
	// Slipping moves the audio, not the clip's edges
	const double trim = m_trimStart;
	setStartTimeOffset(TimePos(clamped));
	m_trimStart = trim;
	playbackPositionChanged();
	Engine::getSong()->setModified();
	return true;
}




void SampleClip::setSampleStartFrame(f_cnt_t startFrame)
{
	m_sample.setStartFrame(startFrame);
}




void SampleClip::setSamplePlayLength(f_cnt_t length)
{
	m_sample.setEndFrame(length);
}




namespace
{

//! NaN from a damaged project must never reach the audio
float sanitizedCurve(float curve)
{
	return std::isfinite(curve) ? std::clamp(curve, -1.f, 1.f) : 0.f;
}

SampleClip::SliceEdit sanitizedEdit(SampleClip::SliceEdit edit)
{
	edit.speed = std::isfinite(edit.speed) && edit.speed > 0. ? std::clamp(edit.speed, 0.05, 20.) : 1.;
	edit.pitch = std::isfinite(edit.pitch) ? std::clamp(edit.pitch, -48., 48.) : 0.;
	edit.gain = std::isfinite(edit.gain) ? std::clamp(edit.gain, 0.f, 1000.f) : 1.f;
	return edit;
}

double sanitizedTrim(double trim)
{
	return std::isfinite(trim) && trim > 0. && trim < 1. ? trim : 0.;
}

//! Fades are saved as whole ticks for other versions, plus the exact length when there is a fraction
void saveFade(QDomElement& element, const QString& name, double ticks)
{
	if (ticks <= 0.) { return; }
	const auto whole = std::lround(ticks);
	element.setAttribute(name, static_cast<int>(whole));
	if (ticks != whole) { element.setAttribute(name + "exact", QString::number(ticks, 'g', 17)); }
}

double loadFade(const QDomElement& element, const QString& name)
{
	const double whole = std::max(0, element.attribute(name, "0").toInt());
	const double exact = element.attribute(name + "exact", "-1").toDouble();
	// Ignore a leftover exact value if something else changed the fade
	return std::abs(exact - whole) <= 0.5 ? std::max(0., exact) : whole;
}

} // namespace




void SampleClip::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	if( _this.parentNode().nodeName() == "clipboard" )
	{
		_this.setAttribute( "pos", -1 );
	}
	else
	{
		_this.setAttribute( "pos", startPosition() );
	}
	_this.setAttribute( "len", length() );
	_this.setAttribute( "muted", isMuted() );
	_this.setAttribute( "src", sampleFile() );
	_this.setAttribute( "off", startTimeOffset() );
	_this.setAttribute("autoresize", QString::number(getAutoResize()));
	if( sampleFile() == "" )
	{
		QString s;
		_this.setAttribute("data", unslicedBuffer()->toBase64());
	}

	_this.setAttribute( "sample_rate", m_sample.sampleRate());
	if (const auto& c = color())
	{
		_this.setAttribute("color", c->name());
	}
	if (m_sample.reversed())
	{
		_this.setAttribute("reversed", "true");
	}
	saveFade(_this, "fadein", m_fadeIn);
	saveFade(_this, "fadeout", m_fadeOut);
	if (m_trimStart > 0.) { _this.setAttribute("trimstart", QString::number(m_trimStart, 'g', 17)); }
	if (m_trimEnd > 0.) { _this.setAttribute("trimend", QString::number(m_trimEnd, 'g', 17)); }
	if (m_fadeInCurve != 0.f) { _this.setAttribute("fadeincurve", m_fadeInCurve); }
	if (m_fadeOutCurve != 0.f) { _this.setAttribute("fadeoutcurve", m_fadeOutCurve); }
	if (gain() != 1.f) { _this.setAttribute("gain", gain()); }
	// Embedded data already stores the resampled rate in sample_rate; only a file has to be resampled again
	// Full precision, so a copy restores exactly the original's ratios and can share its buffer
	if (!sampleFile().isEmpty() && m_resampleRatio != 1.0)
	{
		_this.setAttribute("resample", QString::number(m_resampleRatio, 'g', 17));
	}
	if (!sampleFile().isEmpty() && m_stretchRatio != 1.0)
	{
		_this.setAttribute("stretch", QString::number(m_stretchRatio, 'g', 17));
	}
	// Embedded audio is saved with speed and pitch applied, so only remember how it got there
	if (sampleFile().isEmpty() && m_resampleRatio != 1.0)
	{
		_this.setAttribute("dataresample", QString::number(m_resampleRatio, 'g', 17));
	}
	if (sampleFile().isEmpty() && m_stretchRatio != 1.0)
	{
		_this.setAttribute("datastretch", QString::number(m_stretchRatio, 'g', 17));
	}
	if (m_sampleBpm > 0.) { _this.setAttribute("samplebpm", QString::number(m_sampleBpm, 'g', 17)); }
	if (!m_slices.empty())
	{
		auto slices = _doc.createElement("slices");
		for (const auto& slice : m_slices)
		{
			auto element = _doc.createElement("slice");
			element.setAttribute("start", QString::number(slice.start));
			element.setAttribute("end", QString::number(slice.end));
			if (slice.edit.speed != 1.) { element.setAttribute("speed", QString::number(slice.edit.speed, 'g', 17)); }
			if (slice.edit.pitch != 0.) { element.setAttribute("pitch", QString::number(slice.edit.pitch, 'g', 17)); }
			if (slice.edit.gain != 1.f) { element.setAttribute("gain", QString::number(slice.edit.gain, 'g', 9)); }
			if (slice.edit.reversed) { element.setAttribute("reversed", 1); }
			slices.appendChild(element);
		}
		_this.appendChild(slices);
	}
	// TODO: start- and end-frame
}




void SampleClip::loadSettings( const QDomElement & _this )
{
	const EditScope editScope(m_editDepth);
	if( _this.attribute( "pos" ).toInt() >= 0 )
	{
		movePosition( _this.attribute( "pos" ).toInt() );
	}

	const auto ratio = [&_this](const QString& name) {
		const double value = _this.attribute(name, "1").toDouble();
		return std::isfinite(value) && value > 0. ? value : 1.0;
	};

	// The slices are applied once the audio is loaded. Hold on to what we have, as undo mostly needs the same again.
	const auto oldUnsliced = unslicedBuffer();
	const auto oldRendered = m_sample.buffer();
	unrenderSlices();
	m_slices.clear();

	if (const auto srcFile = _this.attribute("src"); !srcFile.isEmpty())
	{
		if (QFileInfo(PathUtil::toAbsolute(srcFile)).exists())
		{
			const double stretchRatio = ratio("stretch");
			const double resampleRatio = ratio("resample");

			const auto stamp = fileStamp(srcFile);
			if (auto cached = cachedBuffer(srcFile, stamp, stretchRatio, resampleRatio))
			{
				// Another clip (usually the one being copied) already holds exactly this audio, so share it
				setStartTimeOffset(0);
				{
					const auto guard = Engine::audioEngine()->requestChangesGuard();
					m_sample = Sample(std::move(cached));
				}
				m_fileStamp = stamp;
				m_stretchRatio = stretchRatio;
				m_resampleRatio = resampleRatio;
				updateLength();
				playbackPositionChanged();
			}
			else
			{
				setSampleFile(srcFile);
				if (m_sample.sampleSize() > 0)
				{
					if (stretchRatio != 1.0) { applyStretch(stretchRatio, s_loadProgress); }
					if (resampleRatio != 1.0)
					{
						setSampleRate(static_cast<sample_rate_t>(std::lround(m_sample.sampleRate() * resampleRatio)));
						m_resampleRatio = resampleRatio;
					}
					cacheBuffer();
				}
			}
		}
		else { Engine::getSong()->collectError(QString("%1: %2").arg(tr("Sample not found"), srcFile)); }
	}

	// Also when a file is loaded right now: undoing "replace sample" brings back embedded audio (or an empty clip)
	if (_this.attribute("src").isEmpty() && _this.hasAttribute("data"))
	{
		auto sampleRate = _this.hasAttribute("sample_rate") ? _this.attribute("sample_rate").toInt() :
			Engine::audioEngine()->outputSampleRate();

		auto buffer = SampleBuffer::fromBase64(_this.attribute("data"), sampleRate);
		if (oldUnsliced && oldUnsliced->audioFile().isEmpty() && oldUnsliced->size() == buffer->size()
			&& oldUnsliced->sampleRate() == buffer->sampleRate()
			&& std::equal(buffer->begin(), buffer->end(), oldUnsliced->begin(), [](const auto& a, const auto& b) {
				return a.left() == b.left() && a.right() == b.right();
			}))
		{
			buffer = oldUnsliced;
		}
		{
			const auto guard = Engine::audioEngine()->requestChangesGuard();
			m_sample = Sample(std::move(buffer));
		}
		m_fileStamp = {};
		m_resampleRatio = ratio("dataresample");
		m_stretchRatio = ratio("datastretch");
	}
	const auto frames = static_cast<std::int64_t>(m_sample.sampleSize());
	const auto slices = _this.firstChildElement("slices");
	for (auto e = slices.firstChildElement("slice"); !e.isNull(); e = e.nextSiblingElement("slice"))
	{
		auto slice = Slice{std::clamp<std::int64_t>(e.attribute("start").toLongLong(), 0, frames),
			std::clamp<std::int64_t>(e.attribute("end").toLongLong(), 0, frames),
			sanitizedEdit({e.attribute("speed", "1").toDouble(), e.attribute("pitch", "0").toDouble(),
				e.attribute("gain", "1").toFloat(), e.attribute("reversed", "0").toInt() != 0})};
		if (slice.start < slice.end) { m_slices.push_back(slice); }
	}
	renderSlices(s_loadProgress);

	changeLength( _this.attribute( "len" ).toInt() );
	setMuted( _this.attribute( "muted" ).toInt() );
	setStartTimeOffset( _this.attribute( "off" ).toInt() );
	setAutoResize(_this.attribute("autoresize", "1").toInt());

	if (_this.hasAttribute("color"))
	{
		setColor(QColor{_this.attribute("color")});
	}

	const bool reversed = _this.hasAttribute("reversed");
	if (m_sample.reversed() != reversed)
	{
		m_sample.setReversed(reversed);
		emit wasReversed(); // tell SampleClipView to update the view
	}

	setTrims(_this.attribute("trimstart", "0").toDouble(), _this.attribute("trimend", "0").toDouble());
	m_fadeIn = loadFade(_this, "fadein");
	m_fadeOut = loadFade(_this, "fadeout");
	m_fadeInCurve = sanitizedCurve(_this.attribute("fadeincurve", "0").toFloat());
	m_fadeOutCurve = sanitizedCurve(_this.attribute("fadeoutcurve", "0").toFloat());
	m_sample.setAmplification(_this.attribute("gain", "1").toFloat());
	const double sampleBpm = _this.attribute("samplebpm", "0").toDouble();
	m_sampleBpm = std::isfinite(sampleBpm) && sampleBpm > 0. ? sampleBpm : 0.;
	// The tempo may have changed since the clip was saved (undo, or pasting from another project)
	if (m_sampleBpm > 0.) { scheduleTempoUpdate(); }
	emit sampleChanged();
}




void SampleClip::setFadeInTicks(double ticks)
{
	const double value = std::clamp(ticks, 0., contentEnd() - contentStart());
	if (value == m_fadeIn) { return; }
	m_fadeIn = value;
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::setFadeOutTicks(double ticks)
{
	const double value = std::clamp(ticks, 0., contentEnd() - contentStart());
	if (value == m_fadeOut) { return; }
	m_fadeOut = value;
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::setFadeInCurve(float curve)
{
	curve = sanitizedCurve(curve);
	if (curve == m_fadeInCurve) { return; }
	m_fadeInCurve = curve;
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::setFadeOutCurve(float curve)
{
	curve = sanitizedCurve(curve);
	if (curve == m_fadeOutCurve) { return; }
	m_fadeOutCurve = curve;
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::setGain(float gain)
{
	// -inf .. +24 dB
	gain = std::clamp(gain, 0.f, 15.85f);
	if (gain == m_sample.amplification()) { return; }
	m_sample.setAmplification(gain);
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::normalize(float peak)
{
	const auto& buffer = m_sample.buffer();
	if (!buffer || buffer->size() == 0) { return; }

	// Only look at the part of the sample that the clip actually plays
	const auto framesPerTick = Engine::framesPerTick(m_sample.sampleRate());
	const auto size = static_cast<long>(buffer->size());
	auto first = std::lround(contentStart() * framesPerTick);
	auto last = std::lround(contentEnd() * framesPerTick);
	if (m_sample.reversed())
	{
		first = size - std::exchange(last, size - first);
	}
	first = std::clamp(first, 0l, size);
	last = std::clamp(last, first, size);

	float max = 0.f;
	for (auto f = first; f < last; ++f)
	{
		const auto& frame = buffer->data()[f];
		max = std::max({max, std::abs(frame.left()), std::abs(frame.right())});
	}
	if (max > 1e-6f) { setGain(peak / max); }
}




float SampleClip::fadeGain(float pos, float length, float fadeIn, float fadeOut,
	float fadeInCurve, float fadeOutCurve)
{
	if (fadeIn + fadeOut > length && length > 0.f)
	{
		const float scale = length / (fadeIn + fadeOut);
		fadeIn *= scale;
		fadeOut *= scale;
	}

	// Equal-power by default: overlapping fades on two tracks cross over without a dip.
	// A curvature bends that shape while keeping its end points at silence and full level.
	const auto shape = [](float t, float curve) {
		constexpr float halfPi = std::numbers::pi_v<float> / 2.f;
		const float equalPower = std::sin(std::clamp(t, 0.f, 1.f) * halfPi);
		return curve == 0.f ? equalPower : std::pow(equalPower, std::exp2(-3.f * curve));
	};
	float gain = 1.f;
	if (fadeIn > 0.f && pos < fadeIn)
	{
		gain *= shape(pos / fadeIn, fadeInCurve);
	}
	const float untilEnd = length - pos;
	if (fadeOut > 0.f && untilEnd < fadeOut)
	{
		gain *= shape(untilEnd / fadeOut, fadeOutCurve);
	}
	return gain;
}




float SampleClip::envelope(double frame, double framesPerTick) const
{
	const double start = m_trimStart * framesPerTick;
	const double end = (length().getTicks() - m_trimEnd) * framesPerTick;
	if (frame < start || frame >= end) { return 0.f; }
	return fadeGain(static_cast<float>(frame - start), static_cast<float>(end - start),
		static_cast<float>(m_fadeIn * framesPerTick), static_cast<float>(m_fadeOut * framesPerTick),
		m_fadeInCurve, m_fadeOutCurve);
}




void SampleClip::resample(double factor, bool preservePitch, const std::function<void(float)>& progress)
{
	if (factor <= 0. || factor == 1.0 || m_sample.sampleSize() == 0) { return; }
	const EditScope editScope(m_editDepth);

	double stretch = 1.0;
	// The slices are applied to the result
	const auto oldUnslicedSize = unslicedBuffer()->size();
	if (preservePitch)
	{
		unrenderSlices();
		// Keep the sample rate (and so the pitch) and change how many frames the audio spans instead
		const auto oldSize = m_sample.sampleSize();
		applyStretch(m_stretchRatio / factor, progress);
		stretch = static_cast<double>(m_sample.sampleSize()) / oldSize;
	}
	else
	{
		const auto oldRate = static_cast<sample_rate_t>(m_sample.sampleRate());
		const auto newRate = static_cast<sample_rate_t>(std::max(1l, std::lround(oldRate * factor)));
		if (newRate == oldRate) { return; }

		// A faster sample covers fewer ticks, so scale the clip by the same amount the audio shrinks or grows
		stretch = static_cast<double>(oldRate) / newRate;
		unrenderSlices();
		setSampleRate(newRate);
		m_resampleRatio *= static_cast<double>(newRate) / oldRate;
	}

	cacheBuffer();
	rescaleSlices(oldUnslicedSize);
	renderSlices();
	if (m_sampleBpm > 0.) { m_sampleBpm = Engine::getSong()->getTempo() / speed(); }
	rescaleContent(stretch);
	Engine::getSong()->setModified();
	emit sampleChanged();
}




double SampleClip::pitch() const
{
	return 12. * std::log2(m_resampleRatio);
}




void SampleClip::setSpeedAndPitch(double speed, double semitones, const std::function<void(float)>& progress)
{
	if (!(speed > 0.) || !std::isfinite(speed) || !std::isfinite(semitones) || m_sample.sampleSize() == 0) { return; }
	const EditScope editScope(m_editDepth);
	const auto seconds = [this] { return static_cast<double>(m_sample.sampleSize()) / m_sample.sampleRate(); };
	const double oldSeconds = seconds();
	applySpeedAndPitch(speed, semitones, progress);
	if (m_sampleBpm > 0.) { m_sampleBpm = Engine::getSong()->getTempo() / speed; }
	rescaleContent(seconds() / oldSeconds);
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::followTempo(double bpm, const std::function<void(float)>& progress)
{
	if (!(bpm > 0.) || !std::isfinite(bpm))
	{
		m_sampleBpm = 0.;
		Engine::getSong()->setModified();
		emit sampleChanged();
		return;
	}
	m_sampleBpm = bpm;
	setSpeedAndPitch(Engine::getSong()->getTempo() / bpm, pitch(), progress);
}




void SampleClip::scheduleTempoUpdate()
{
	// Tempo automation changes the tempo from the audio thread, where nothing may be stretched.
	// Waiting a bit also avoids stretching again and again while a knob is turned.
	m_tempoUpdatePending = true;
	s_tempoUpdatesPending = true;
	QMetaObject::invokeMethod(this, [this] { if (m_tempoUpdatePending) { m_tempoTimer.start(); } }, Qt::QueuedConnection);
}




void SampleClip::flushTempoUpdates()
{
	if (!s_tempoUpdatesPending.exchange(false)) { return; }
	for (const TrackContainer* container : {static_cast<TrackContainer*>(Engine::getSong()),
		static_cast<TrackContainer*>(Engine::patternStore())})
	{
		for (Track* track : container->tracks())
		{
			for (Clip* clip : track->getClips())
			{
				auto sampleClip = dynamic_cast<SampleClip*>(clip);
				if (!sampleClip || !sampleClip->m_tempoUpdatePending) { continue; }
				sampleClip->m_tempoTimer.stop();
				sampleClip->updateToTempo();
			}
		}
	}
}




void SampleClip::updateToTempo()
{
	if (m_editDepth > 0)
	{
		scheduleTempoUpdate();
		return;
	}
	m_tempoUpdatePending = false;
	if (!(m_sampleBpm > 0.) || m_sample.sampleSize() == 0) { return; }
	const double newSpeed = Engine::getSong()->getTempo() / m_sampleBpm;
	if (std::abs(newSpeed / speed() - 1.) > 1.5e-4) { applySpeedAndPitch(newSpeed, pitch(), {}); }
	// Remember where the sample starts at the new tempo
	m_startFrameOffset = startTimeOffset() * Engine::framesPerTick();
	playbackPositionChanged();
	emit sampleChanged();
}




void SampleClip::applySpeedAndPitch(double speed, double semitones, const std::function<void(float)>& progress)
{
	const auto oldUnslicedSize = unslicedBuffer()->size();
	unrenderSlices();

	// Resampling changes speed and pitch together, so it has to provide the pitch; stretching makes up the speed
	const double resampleRatio = std::exp2(semitones / 12.);
	const double stretchRatio = resampleRatio / speed;
	// The same tolerance that timeStretch() has: sample rates are whole numbers, so the ratios are never exact
	if (std::abs(stretchRatio / m_stretchRatio - 1.) > 1e-4)
	{
		// Copies of a loop all follow the tempo, but it has to be stretched only once
		if (auto shared = cachedBuffer(sampleFile(), m_fileStamp, stretchRatio, m_resampleRatio))
		{
			swapBuffer(std::move(shared));
			m_stretchRatio = stretchRatio;
		}
		else { applyStretch(stretchRatio, progress); }
	}

	const auto oldRate = static_cast<sample_rate_t>(m_sample.sampleRate());
	const auto originalRate = std::max(1l, std::lround(oldRate / m_resampleRatio));
	const auto newRate = static_cast<sample_rate_t>(std::max(1l, std::lround(originalRate * resampleRatio)));
	if (newRate != oldRate)
	{
		setSampleRate(newRate);
		m_resampleRatio = static_cast<double>(newRate) / originalRate;
	}

	cacheBuffer();
	rescaleSlices(oldUnslicedSize);
	renderSlices();
}




void SampleClip::rescaleContent(double factor)
{
	if (getAutoResize()) { updateLength(); }
	else if (m_trimStart > 0. || m_trimEnd > 0.)
	{
		placeContent(startPosition(), contentStart() * factor, contentEnd() * factor);
	}
	else
	{
		const auto newLength = static_cast<tick_t>(std::lround(length() * factor));
		const auto newOffset = static_cast<tick_t>(std::lround(startTimeOffset() * factor));
		changeLength(newLength);
		setStartTimeOffset(newOffset);
	}
}




void SampleClip::setTrims(double start, double end)
{
	m_trimStart = sanitizedTrim(start);
	m_trimEnd = sanitizedTrim(end);
	// Never trim away all of a one tick long clip
	if (m_trimStart + m_trimEnd >= length()) { m_trimEnd = 0.; }
}




double SampleClip::contentLength() const
{
	return static_cast<double>(m_sample.sampleSize()) / Engine::framesPerTick(m_sample.sampleRate());
}




void SampleClip::placeContent(tick_t position, double start, double end)
{
	// Absorb rounding errors, so an edge on a tick doesn't grow the clip by another one
	const auto snapped = [](double ticks) {
		return std::abs(ticks - std::round(ticks)) < 1e-6 ? std::round(ticks) : ticks;
	};
	start = snapped(start);
	end = snapped(end);
	const auto firstTick = static_cast<tick_t>(std::floor(start));
	const auto lastTick = std::max(firstTick + 1, static_cast<tick_t>(std::ceil(end)));

	const auto guard = Engine::audioEngine()->requestChangesGuard();
	setAutoResize(false);
	setStartTimeOffset(-firstTick);
	changeLength(lastTick - firstTick);
	setTrims(start - firstTick, lastTick - end);
	movePosition(position);
}




void SampleClip::setContentRange(double start, double end)
{
	// The audio stays where it is, and clips can't start before the song does
	const tick_t origin = startPosition() + startTimeOffset();
	const double minLength = 1. / Engine::framesPerTick(m_sample.sampleRate());
	start = std::max(start, static_cast<double>(-origin));
	end = std::max(end, start + minLength);
	if (start == contentStart() && end == contentEnd()) { return; }

	placeContent(origin + static_cast<tick_t>(std::floor(start + 1e-6)), start, end);
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit sampleChanged();
}




SampleClip* SampleClip::cutContent(double from, double to)
{
	const double start = contentStart();
	const double end = contentEnd();
	from = std::clamp(from, start, end);
	to = std::clamp(to, from, end);
	const double minLength = 1. / Engine::framesPerTick(m_sample.sampleRate());
	const bool keepLeft = from - start >= minLength;
	const bool keepRight = end - to >= minLength;
	if (!keepLeft && !keepRight) { return nullptr; }
	if (!keepLeft || !keepRight)
	{
		// Nothing is left on one side, so this only moves an edge
		if (to > from) { keepLeft ? setContentRange(start, from) : setContentRange(to, end); }
		return nullptr;
	}

	auto right = clone();
	right->setContentRange(to, end);
	setContentRange(start, from);

	// The fades stay at the outer edges
	setFadeOutTicks(0.);
	setFadeOutCurve(0.f);
	right->setFadeInTicks(0.);
	right->setFadeInCurve(0.f);
	return right;
}




std::int64_t SampleClip::Slice::length() const
{
	return std::max<std::int64_t>(1, std::llround((end - start) / edit.speed));
}




void SampleClip::reverse()
{
	m_sample.setReversed(!m_sample.reversed());
	const double total = contentLength();
	if (m_trimStart > 0. || m_trimEnd > 0.)
	{
		placeContent(startPosition(), total - contentEnd(), total - contentStart());
	}
	else { setStartTimeOffset(length() - startTimeOffset() - sampleLength()); }
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit wasReversed();
}




void SampleClip::applyStretch(double stretchRatio, const std::function<void(float)>& progress)
{
	// Stretch from the file when there is one, so repeated changes don't pile up stretching artifacts
	auto source = m_sample.buffer();
	double ratio = stretchRatio / m_stretchRatio;
	auto sampleRate = m_sample.sampleRate();
	if (m_stretchRatio != 1.0 && !sampleFile().isEmpty())
	{
		const auto stamp = fileStamp(sampleFile());
		auto file = cachedBuffer(sampleFile(), stamp, 1.0, 1.0);
		if (!file) { file = SampleBuffer::fromFile(sampleFile()); }
		if (!file->empty())
		{
			source = std::move(file);
			ratio = stretchRatio;
			// The file may have changed on disk since it was first loaded, rate included
			sampleRate = static_cast<sample_rate_t>(std::max(1l, std::lround(source->sampleRate() * m_resampleRatio)));
			m_fileStamp = stamp;
		}
	}

	setSampleFrames(dsp::timeStretch(source->data(), source->size(), ratio, source->sampleRate(), progress), sampleRate);
	m_stretchRatio = stretchRatio;
}




SampleClip::FileStamp SampleClip::fileStamp(const QString& file)
{
	const auto info = QFileInfo{PathUtil::toAbsolute(file)};
	if (!info.exists()) { return {}; }
	return {info.lastModified().toMSecsSinceEpoch(), info.size()};
}




std::shared_ptr<const SampleBuffer> SampleClip::cachedBuffer(const QString& file, const FileStamp& stamp,
	double stretchRatio, double resampleRatio)
{
	if (file.isEmpty() || !stamp.valid()) { return nullptr; }

	const auto lock = std::lock_guard{bufferCacheMutex()};
	auto& cache = bufferCache();
	const auto it = cache.find({PathUtil::toAbsolute(file), stamp.modified, stamp.size, stretchRatio, resampleRatio});
	if (it == cache.end()) { return nullptr; }
	auto buffer = it->second.lock();
	if (!buffer) { cache.erase(it); }
	return buffer;
}




void SampleClip::cacheBuffer() const
{
	const auto& buffer = m_sample.buffer();
	if (sampleFile().isEmpty() || !m_fileStamp.valid() || !buffer || buffer->empty()) { return; }

	const auto lock = std::lock_guard{bufferCacheMutex()};
	auto& cache = bufferCache();
	std::erase_if(cache, [](const auto& entry) { return entry.second.expired(); });
	cache[{PathUtil::toAbsolute(sampleFile()), m_fileStamp.modified, m_fileStamp.size, m_stretchRatio, m_resampleRatio}]
		= buffer;
}




void SampleClip::setSampleRate(sample_rate_t sampleRate)
{
	const auto& old = *m_sample.buffer();
	setSampleFrames(std::vector<SampleFrame>(old.begin(), old.end()), sampleRate);
}




void SampleClip::setSampleFrames(std::vector<SampleFrame> frames, sample_rate_t sampleRate)
{
	swapBuffer(std::make_shared<SampleBuffer>(std::move(frames), sampleRate, m_sample.buffer()->audioFile()));
}




void SampleClip::swapBuffer(std::shared_ptr<const SampleBuffer> buffer)
{
	auto sample = Sample(std::move(buffer));
	sample.setReversed(m_sample.reversed());
	sample.setAmplification(m_sample.amplification());

	const auto guard = Engine::audioEngine()->requestChangesGuard();
	m_sample = std::move(sample);
}




std::vector<double> SampleClip::sliceEdges() const
{
	if (m_slices.empty()) { return {}; }
	auto edges = std::vector<double>{0.};
	const auto add = [&edges](const Slice& slice) { edges.push_back(edges.back() + slice.length()); };
	if (m_sample.reversed()) { std::for_each(m_slices.rbegin(), m_slices.rend(), add); }
	else { std::for_each(m_slices.begin(), m_slices.end(), add); }
	return edges;
}




SampleClip::SliceEdit SampleClip::sliceEdit(int index) const
{
	if (index < 0 || index >= sliceCount()) { return {}; }
	return m_slices[m_sample.reversed() ? sliceCount() - 1 - index : index].edit;
}




bool SampleClip::splitSlice(double frame)
{
	const auto size = static_cast<std::int64_t>(m_sample.sampleSize());
	auto position = static_cast<std::int64_t>(std::llround(frame));
	if (m_sample.reversed()) { position = size - position; }
	if (position <= 0 || position >= size) { return false; }

	auto slices = m_slices;
	if (slices.empty()) { slices.push_back({0, size, {}}); }
	auto it = slices.begin();
	while (it != slices.end() && position >= it->length())
	{
		position -= it->length();
		++it;
	}
	if (it == slices.end() || position == 0 || it->end - it->start < 2) { return false; }

	// Where that is in the unsliced audio; a reversed slice plays its end first
	const auto consumed = std::clamp<std::int64_t>(std::llround(position * it->edit.speed), 1, it->end - it->start - 1);
	auto first = *it;
	auto second = *it;
	if (it->edit.reversed) { first.start = second.end = it->end - consumed; }
	else { first.end = second.start = it->start + consumed; }
	*it = first;
	slices.insert(it + 1, second);

	m_slices = std::move(slices);
	return true;
}




bool SampleClip::slice(std::vector<double> frames)
{
	// Backwards, so rounding in one slice can't move the edges that are still to come
	std::sort(frames.begin(), frames.end(), std::greater<>{});
	bool sliced = false;
	for (const double frame : frames) { sliced = splitSlice(frame) || sliced; }
	if (!sliced) { return false; }
	renderSlices();
	Engine::getSong()->setModified();
	emit sampleChanged();
	return true;
}




bool SampleClip::warpSlices(const std::vector<double>& edges, bool preservePitch, const std::function<void(float)>& progress)
{
	const auto oldEdges = sliceEdges();
	if (oldEdges.empty() || edges.size() != oldEdges.size() || edges.front() != 0.) { return false; }
	auto slices = m_slices;
	for (std::size_t i = 0; i < slices.size(); ++i)
	{
		const auto length = std::llround(edges[i + 1]) - std::llround(edges[i]);
		auto& slice = slices[m_sample.reversed() ? slices.size() - 1 - i : i];
		if (length == slice.length()) { continue; }
		if (length < 1) { return false; }
		const double speed = static_cast<double>(slice.end - slice.start) / length;
		if (speed < 0.05 || speed > 20.) { return false; }
		if (!preservePitch) { slice.edit.pitch = std::clamp(slice.edit.pitch + 12. * std::log2(speed / slice.edit.speed), -48., 48.); }
		slice.edit.speed = speed;
	}
	if (slices == m_slices) { return false; }
	const EditScope editScope(m_editDepth);

	m_slices = std::move(slices);
	renderSlices(progress);
	// If only edges in between moved, the clip keeps its place in the song
	if (sliceEdges().back() != oldEdges.back()) { followSliceEdges(oldEdges); }
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit sampleChanged();
	return true;
}




void SampleClip::editSlice(int index, SliceEdit edit, const std::function<void(float)>& progress)
{
	if (index < 0 || index >= sliceCount()) { return; }
	edit = sanitizedEdit(edit);
	auto& slice = m_slices[m_sample.reversed() ? sliceCount() - 1 - index : index];
	if (slice.edit == edit) { return; }
	const EditScope editScope(m_editDepth);

	const auto oldEdges = sliceEdges();
	slice.edit = edit;
	renderSlices(progress);
	followSliceEdges(oldEdges);
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit sampleChanged();
}




bool SampleClip::joinSlices(int index)
{
	if (index < 0 || index + 1 >= sliceCount()) { return false; }
	const bool mirrored = m_sample.reversed();
	const int first = mirrored ? sliceCount() - 2 - index : index;
	auto& a = m_slices[first];
	const auto& b = m_slices[first + 1];
	if (a.end != b.start && b.end != a.start) { return false; }

	// Spread a difference in speed evenly, so the other edges stay in place
	auto edit = mirrored ? b.edit : a.edit;
	if (a.edit.speed != b.edit.speed)
	{
		edit.speed = static_cast<double>(a.end - a.start + b.end - b.start) / (a.length() + b.length());
	}
	auto oldEdges = sliceEdges();
	oldEdges.erase(oldEdges.begin() + index + 1);
	a = {std::min(a.start, b.start), std::max(a.end, b.end), edit};
	m_slices.erase(m_slices.begin() + first + 1);
	// A single untouched slice is the same as none
	const bool last = m_slices.size() == 1 && m_slices.front().edit == SliceEdit{};
	renderSlices();
	followSliceEdges(oldEdges);
	if (last) { m_slices.clear(); }
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit sampleChanged();
	return true;
}




void SampleClip::clearSlices()
{
	if (m_slices.empty()) { return; }
	const auto size = static_cast<std::int64_t>(unslicedBuffer()->size());
	const auto oldEdges = std::vector<double>{0., static_cast<double>(m_sample.sampleSize())};
	m_slices = {{0, size, {}}};
	renderSlices();
	followSliceEdges(oldEdges);
	m_slices.clear();
	playbackPositionChanged();
	Engine::getSong()->setModified();
	emit sampleChanged();
}




void SampleClip::followSliceEdges(const std::vector<double>& oldEdges)
{
	const auto newEdges = sliceEdges();
	if (oldEdges.size() != newEdges.size() || oldEdges == newEdges) { return; }
	if (getAutoResize())
	{
		updateLength();
		return;
	}
	if (!manuallyResizable()) { return; }

	const double framesPerTick = Engine::framesPerTick(m_sample.sampleRate());
	const auto moved = [&](double ticks) {
		const double frame = ticks * framesPerTick;
		if (frame <= 0.) { return ticks; }
		for (std::size_t i = 1; i < oldEdges.size(); ++i)
		{
			if (frame > oldEdges[i]) { continue; }
			const double scale = (newEdges[i] - newEdges[i - 1]) / (oldEdges[i] - oldEdges[i - 1]);
			return (newEdges[i - 1] + (frame - oldEdges[i - 1]) * scale) / framesPerTick;
		}
		return (frame + newEdges.back() - oldEdges.back()) / framesPerTick;
	};
	placeContent(startPosition(), moved(contentStart()), moved(contentEnd()));
}




void SampleClip::unrenderSlices()
{
	if (!m_unslicedBuffer) { return; }
	swapBuffer(std::exchange(m_unslicedBuffer, nullptr));
}




void SampleClip::rescaleSlices(std::size_t oldSize)
{
	const auto newSize = m_sample.sampleSize();
	if (m_slices.empty() || oldSize == newSize || oldSize == 0) { return; }
	const auto scaled = [scale = static_cast<double>(newSize) / oldSize](std::int64_t frame) {
		return static_cast<std::int64_t>(std::llround(frame * scale));
	};
	for (auto& slice : m_slices)
	{
		slice.start = scaled(slice.start);
		slice.end = scaled(slice.end);
	}
	std::erase_if(m_slices, [](const Slice& slice) { return slice.start >= slice.end; });
}




void SampleClip::renderSlices(const std::function<void(float)>& progress)
{
	const auto source = unslicedBuffer();
	bool changed = false;
	std::int64_t next = 0;
	for (const auto& slice : m_slices)
	{
		changed = changed || slice.start != next || slice.edit != SliceEdit{};
		next = slice.end;
	}
	changed = changed || (!m_slices.empty() && next != static_cast<std::int64_t>(source->size()));
	if (!changed)
	{
		unrenderSlices();
		return;
	}

	auto rendered = renderedSlices(source, m_slices, progress);
	if (rendered != m_sample.buffer()) { swapBuffer(std::move(rendered)); }
	m_unslicedBuffer = source;
}




std::shared_ptr<const SampleBuffer> SampleClip::renderedSlices(const std::shared_ptr<const SampleBuffer>& source,
	const std::vector<Slice>& slices, const std::function<void(float)>& progress)
{
	// Like bufferCache(): copies of a clip and undo can use the result again as long as some clip holds it
	struct CacheEntry
	{
		std::weak_ptr<const SampleBuffer> source;
		std::vector<Slice> slices;
		std::weak_ptr<const SampleBuffer> result;
	};
	static auto cache = std::vector<CacheEntry>{};
	static auto mutex = std::mutex{};
	{
		const auto lock = std::lock_guard{mutex};
		std::erase_if(cache, [](const CacheEntry& entry) { return entry.source.expired() || entry.result.expired(); });
		for (const auto& entry : cache)
		{
			if (entry.source.lock() != source || entry.slices != slices) { continue; }
			if (auto result = entry.result.lock()) { return result; }
		}
	}

	const auto rate = source->sampleRate();
	std::vector<SampleFrame> output;
	const Slice* previous = nullptr;
	std::size_t done = 0;
	for (const auto& slice : slices)
	{
		const auto target = static_cast<std::size_t>(slice.length());
		std::vector<SampleFrame> frames(source->data() + slice.start, source->data() + slice.end);
		if (slice.edit.reversed) { std::reverse(frames.begin(), frames.end()); }
		if (slice.edit.speed != 1. || slice.edit.pitch != 0.)
		{
			// As for the whole clip: stretch first, then resample to get the pitch
			const double pitchRatio = std::exp2(slice.edit.pitch / 12.);
			const double stretch = pitchRatio * target / frames.size();
			const auto sliceProgress = [&](float part) {
				if (progress) { progress((done + part) / slices.size()); }
			};
			frames = dsp::timeStretch(frames.data(), frames.size(), stretch, rate, sliceProgress);
			if (frames.size() != target && !frames.empty())
			{
				std::vector<SampleFrame> resampled(target);
				auto resampler = AudioResampler(AudioResampler::Mode::SincMedium);
				resampler.setRatio(std::clamp(static_cast<double>(target) / frames.size(), 1. / 256., 256.));
				// The resampler needs some input behind the end to finish
				const auto silence = std::vector<SampleFrame>(4096);
				std::size_t used = 0;
				std::size_t generated = 0;
				while (generated < target)
				{
					const bool flushing = used >= frames.size();
					const auto input = flushing ? silence.data() : frames.data() + used;
					const auto available = flushing ? silence.size() : frames.size() - used;
					const auto result = resampler.process({&input->left(), 2, available},
						{&resampled[generated].left(), 2, target - generated});
					if (result.inputFramesUsed == 0 && result.outputFramesGenerated == 0) { break; }
					used += result.inputFramesUsed;
					generated += result.outputFramesGenerated;
				}
				frames = std::move(resampled);
			}
			frames.resize(target);
		}
		if (slice.edit.gain != 1.f) { for (auto& frame : frames) { frame *= slice.edit.gain; } }

		// Edits leave a step in the wave at the slice's edges, which clicks. Let it decay over 2 ms instead.
		const bool seamless = previous && previous->edit == slice.edit
			&& slice.edit.speed == 1. && slice.edit.pitch == 0.
			&& (slice.edit.reversed ? slice.end == previous->start : slice.start == previous->end);
		if (previous && !seamless)
		{
			const auto length = std::min<std::size_t>(frames.size(), std::max(1, static_cast<int>(rate * 0.002)));
			const auto step = output.back() + frames.front() * -1.f;
			for (std::size_t i = 0; i < length; ++i)
			{
				const float remaining = 1.f - static_cast<float>(i) / length;
				frames[i] += step * (remaining * remaining);
			}
		}
		output.insert(output.end(), frames.begin(), frames.end());
		previous = &slice;
		++done;
	}

	auto result = std::make_shared<const SampleBuffer>(std::move(output), rate, source->audioFile());
	const auto lock = std::lock_guard{mutex};
	cache.push_back({source, slices, result});
	return result;
}




gui::ClipView * SampleClip::createView( gui::TrackView * _tv )
{
	return new gui::SampleClipView( this, _tv );
}




bool SampleClip::isUnmodifiedFile() const
{
	return !sampleFile().isEmpty()
		&& !m_sample.reversed()
		&& !hasSliceEffects()
		&& m_stretchRatio == 1.0
		&& m_resampleRatio == 1.0
		&& startTimeOffset() == 0
		&& length() == sampleLength()
		&& m_sample.amplification() == 1.f
		&& !hasEnvelope();
}




std::shared_ptr<const SampleBuffer> SampleClip::renderClipBuffer() const
{
	const auto& buffer = m_sample.buffer();
	if (!buffer || buffer->empty()) { return SampleBuffer::emptyBuffer(); }

	const auto sampleRate = m_sample.sampleRate();
	const auto framesPerTick = Engine::framesPerTick(sampleRate);
	const auto size = static_cast<long>(buffer->size());
	// In playback order, so mirrored below if the sample is reversed
	long first = std::lround(contentStart() * framesPerTick);
	long last = std::max(first + 1, std::lround(contentEnd() * framesPerTick));
	first = std::clamp(first, 0l, size);
	last = std::clamp(last, first, size);
	if (first >= last) { return SampleBuffer::emptyBuffer(); }

	const auto count = static_cast<std::size_t>(last - first);
	std::vector<SampleFrame> frames(count);
	const float clipGain = m_sample.amplification();
	const bool reversed = m_sample.reversed();
	const double clipStart = -startTimeOffset().getTicks() * static_cast<double>(framesPerTick);

	for (std::size_t i = 0; i < count; ++i)
	{
		const auto srcIdx = reversed
			? static_cast<std::size_t>(size - 1 - first - static_cast<long>(i))
			: static_cast<std::size_t>(first + static_cast<long>(i));
		// The region above already is trimmed; keep rounding from silencing its first or last frame
		const double pos = std::clamp(first + static_cast<double>(i) - clipStart, m_trimStart * framesPerTick,
			std::nextafter((length() - m_trimEnd) * framesPerTick, 0.));
		const float env = clipGain * (hasEnvelope() ? envelope(pos, framesPerTick) : 1.f);
		frames[i] = buffer->data()[srcIdx] * env;
	}

	return std::make_shared<SampleBuffer>(std::move(frames), sampleRate);
}




QString SampleClip::encodeSampleDragData() const
{
	const auto rendered = renderClipBuffer();
	if (!rendered || rendered->empty()) { return {}; }

	QString displayName = name();
	if (displayName.isEmpty() && !sampleFile().isEmpty())
	{
		displayName = PathUtil::cleanName(sampleFile());
	}

	QDomDocument doc;
	QDomElement elem = doc.createElement(QStringLiteral("sampleclipdata"));
	elem.setAttribute(QStringLiteral("name"), displayName);
	elem.setAttribute(QStringLiteral("samplerate"), static_cast<int>(rendered->sampleRate()));
	elem.setAttribute(QStringLiteral("data"), rendered->toBase64());
	doc.appendChild(elem);
	return doc.toString(-1);
}




std::shared_ptr<const SampleBuffer> SampleClip::decodeSampleDragData(const QString& data, QString* nameOut)
{
	QDomDocument doc;
	if (!doc.setContent(data)) { return SampleBuffer::emptyBuffer(); }

	const QDomElement elem = doc.documentElement();
	if (elem.tagName() != QStringLiteral("sampleclipdata")) { return SampleBuffer::emptyBuffer(); }

	if (nameOut) { *nameOut = elem.attribute(QStringLiteral("name")); }
	const int sampleRate = elem.attribute(QStringLiteral("samplerate")).toInt();
	const QString base64 = elem.attribute(QStringLiteral("data"));
	if (base64.isEmpty()) { return SampleBuffer::emptyBuffer(); }

	return SampleBuffer::fromBase64(base64, sampleRate > 0 ? sampleRate : Engine::audioEngine()->outputSampleRate());
}


} // namespace lmms
