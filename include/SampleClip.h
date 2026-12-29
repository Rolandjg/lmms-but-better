/*
 * SampleClip.h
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

#ifndef LMMS_SAMPLE_CLIP_H
#define LMMS_SAMPLE_CLIP_H

#include <atomic>
#include <cmath>
#include <functional>
#include <cstdint>
#include <memory>
#include <vector>

#include <QTimer>

#include "Clip.h"
#include "Sample.h"

namespace lmms
{

class SampleBuffer;

namespace gui
{

class SampleClipView;

} // namespace gui


class SampleClip : public Clip
{
	Q_OBJECT
	mapPropertyFromModel(bool,isRecord,setRecord,m_recordModel);
public:
	SampleClip(Track* track, Sample sample, bool isPlaying);
	SampleClip(Track* track);
	~SampleClip() override;

	SampleClip& operator=( const SampleClip& that ) = delete;

	void changeLength( const TimePos & _length ) override;
	const QString& sampleFile() const;
	bool hasSampleFileLoaded(const QString & filename) const;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;
	inline QString nodeName() const override
	{
		return "sampleclip";
	}

	Sample& sample()
	{
		return m_sample;
	}

	TimePos sampleLength() const;
	//! Inclusive [min, max] bounds for startTimeOffset() when slip-editing this clip
	std::pair<tick_t, tick_t> slipOffsetBounds() const;
	//! Shift startTimeOffset() by @p deltaTicks, clamped to slipOffsetBounds(). Returns true if changed.
	bool slipStartTimeOffset(tick_t deltaTicks);
	void setSampleStartFrame( f_cnt_t startFrame );
	void setSamplePlayLength( f_cnt_t length );
	void setStartTimeOffset(const TimePos& startTimeOffset) override;
	gui::ClipView * createView( gui::TrackView * _tv ) override;

	//! Clips sit on whole ticks, which is too coarse for editing audio. The trims silence a fraction of a tick
	//! (0 <= trim < 1) at the clip's left and right edge, so a clip can start and end between ticks.
	double trimStart() const { return m_trimStart; }
	double trimEnd() const { return m_trimEnd; }
	void setTrims(double start, double end);

	//! The audible part of the sample in (fractional) ticks from the sample's first frame
	double contentStart() const { return m_trimStart - startTimeOffset().getTicks(); }
	double contentEnd() const { return length().getTicks() - startTimeOffset().getTicks() - m_trimEnd; }
	//! The exact length of the sample in ticks
	double contentLength() const;
	//! Change which part of the sample is audible without moving the audio on the timeline
	void setContentRange(double start, double end);
	//! Cut the audible part between @p from and @p to out of the clip, leaving a gap on the timeline.
	//! If both are the same the clip is just split there.
	//! @return the new clip to the right of the cut, or null if the cut reached an edge (or nothing could be cut)
	SampleClip* cutContent(double from, double to);
	//! Play the sample backwards, keeping the same part of it audible
	void reverse();

	//! What is done to one slice of the sample
	struct SliceEdit
	{
		double speed = 1.;
		double pitch = 0.; //!< semitones
		float gain = 1.f;
		bool reversed = false;
		bool operator==(const SliceEdit&) const = default;
	};
	//! Slices divide the sample inside the clip, so parts of it can be edited while it stays one clip.
	//! They are applied on top of the untouched audio. Indices and frames are in playback order.
	//! There are no slices until the first call of slice().
	int sliceCount() const { return static_cast<int>(m_slices.size()); }
	//! The sliceCount() + 1 edges of the slices, in frames of sample()
	std::vector<double> sliceEdges() const;
	SliceEdit sliceEdit(int index) const;
	//! Slice the sample at @p frame without changing how it sounds. Returns false if there already is an edge.
	bool slice(double frame) { return slice(std::vector<double>{frame}); }
	bool slice(std::vector<double> frames);
	//! Move the edges of the slices by stretching the audio between them, like warp markers. @p edges replaces
	//! sliceEdges(). Without @p preservePitch the pitch follows the speed. Returns false if @p edges is not usable.
	bool warpSlices(const std::vector<double>& edges, bool preservePitch, const std::function<void(float)>& progress = {});
	//! Replace the edit of a slice. If its length changes, the clip gets longer or shorter by the same amount.
	void editSlice(int index, SliceEdit edit, const std::function<void(float)>& progress = {});
	//! Join a slice with the next one, which takes over its edit. Together they stay as long as they were.
	//! Returns false if they can't be joined because they don't hold adjacent audio.
	bool joinSlices(int index);
	//! Remove all slices and what was done to them
	void clearSlices();
	//! Whether any slice makes sample() differ from the audio the clip was made from
	bool hasSliceEffects() const { return m_unslicedBuffer != nullptr; }
	//! The audio without the slices' edits
	std::shared_ptr<const SampleBuffer> unslicedBuffer() const { return m_unslicedBuffer ? m_unslicedBuffer : m_sample.buffer(); }

	//! Fade lengths in ticks, measured from the clip's (trimmed) left and right edges
	TimePos fadeIn() const { return static_cast<tick_t>(std::lround(m_fadeIn)); }
	TimePos fadeOut() const { return static_cast<tick_t>(std::lround(m_fadeOut)); }
	double fadeInTicks() const { return m_fadeIn; }
	double fadeOutTicks() const { return m_fadeOut; }
	void setFadeIn(const TimePos& ticks) { setFadeInTicks(ticks.getTicks()); }
	void setFadeOut(const TimePos& ticks) { setFadeOutTicks(ticks.getTicks()); }
	void setFadeInTicks(double ticks);
	void setFadeOutTicks(double ticks);
	//! Fade curvature in [-1, 1]: 0 is equal power, positive bulges towards louder, negative sags towards quieter
	float fadeInCurve() const { return m_fadeInCurve; }
	float fadeOutCurve() const { return m_fadeOutCurve; }
	void setFadeInCurve(float curve);
	void setFadeOutCurve(float curve);

	//! Clip gain as a linear factor (applied through the sample's amplification)
	float gain() const { return m_sample.amplification(); }
	void setGain(float gain);
	//! Set the gain so the loudest sample of the played region hits @p peak (linear)
	void normalize(float peak = 1.f);

	//! Fade gain at @p pos inside a clip of @p length, all in the same unit.
	//! Overlapping fades are scaled down so they meet instead of overlapping.
	static float fadeGain(float pos, float length, float fadeIn, float fadeOut,
		float fadeInCurve = 0.f, float fadeOutCurve = 0.f);

	//! Whether envelope() is anything but 1 inside the clip
	bool hasEnvelope() const { return m_fadeIn > 0. || m_fadeOut > 0. || m_trimStart > 0. || m_trimEnd > 0.; }
	//! Combined gain of the fades and trims at @p frame, counted from the clip's left edge
	float envelope(double frame, double framesPerTick) const;

	//! Playback speed (1 = original) and pitch in semitones relative to the original sample
	double speed() const { return m_resampleRatio / m_stretchRatio; }
	double pitch() const;
	//! Set speed and pitch independently of each other, time-stretching only if needed.
	//! The clip keeps its start position and keeps covering the same part of the sample.
	void setSpeedAndPitch(double speed, double semitones, const std::function<void(float)>& progress = {});

	//! The tempo of the sample itself if the clip follows the song's tempo, else 0
	double sampleBpm() const { return m_sampleBpm; }
	//! Make a sample with a tempo of @p bpm match the song's tempo, now and whenever that changes. The clip then
	//! keeps its place and length in bars. With 0, the clip stops following and stays as it is.
	void followTempo(double bpm, const std::function<void(float)>& progress = {});
	//! Whether any clip still has to be stretched to a changed song tempo. Can be called from any thread.
	static bool tempoUpdatesPending() { return s_tempoUpdatesPending; }
	//! Stretch those clips now rather than when the tempo has settled. Only for the GUI thread.
	static void flushTempoUpdates();

	//! Speed the sample up (or slow it down) by @p factor, changing tempo and pitch together like a turntable,
	//! or with @p preservePitch, time-stretch it so only the tempo changes.
	//! The clip's length and start offset follow so it keeps covering the same part of the sample.
	//! @p progress, if set, is called with the fraction done while time-stretching.
	void resample(double factor, bool preservePitch = false, const std::function<void(float)>& progress = {});

	//! Called with the fraction done while loadSettings time-stretches a sample, so callers restoring clips
	//! (pasting, dropping) can show progress. Empty for none.
	static void setLoadProgress(std::function<void(float)> callback) { s_loadProgress = std::move(callback); }


	bool isPlaying() const;
	void setIsPlaying(bool isPlaying);
	void setSampleBuffer(std::shared_ptr<const SampleBuffer> sb);

	//! True when the clip plays its backing sampleFile() unmodified (no reverse, stretch, trim, gain, or fades)
	bool isUnmodifiedFile() const;
	//! Render the clip's played region with reverse, clip gain, and fades baked into a standalone buffer
	std::shared_ptr<const SampleBuffer> renderClipBuffer() const;
	//! Serialize the clip's played audio + name + sample rate for drag-and-drop ("sampleclip_data")
	QString encodeSampleDragData() const;
	//! Deserialize a "sampleclip_data" drag payload back into a SampleBuffer (and optional display name)
	LMMS_EXPORT static std::shared_ptr<const SampleBuffer> decodeSampleDragData(const QString& data, QString* nameOut = nullptr);

	//! Incremental live-recording waveform display state (GUI thread only)
	struct LivePeak
	{
		float min = 0.0f;
		float max = 0.0f;
	};
	bool isLiveRecording() const { return m_liveRecording; }
	void beginLiveRecording(sample_rate_t sampleRate);
	void appendLivePeaks(const LivePeak* peaks, std::size_t count, f_cnt_t totalFrames);
	void finishLiveRecording();
	const std::vector<LivePeak>& livePeaks() const { return m_livePeaks; }
	f_cnt_t liveRecordedFrames() const { return m_liveRecordedFrames; }
	sample_rate_t liveSampleRate() const { return m_liveSampleRate; }

	SampleClip* clone() override;

public slots:
	void setSampleFile(const QString& sf);
	void updateLength();
	void toggleRecord();
	void playbackPositionChanged();
	void updateTrackClips();
	void tempoChanged();

protected:
	SampleClip( const SampleClip& orig );

private:
	Sample m_sample;
	BoolModel m_recordModel;
	bool m_isPlaying;
	int m_startFrameOffset;
	bool m_liveRecording = false;
	f_cnt_t m_liveRecordedFrames = 0;
	sample_rate_t m_liveSampleRate = 44100;
	std::vector<LivePeak> m_livePeaks;
	double m_fadeIn = 0.;
	double m_fadeOut = 0.;
	double m_trimStart = 0.;
	double m_trimEnd = 0.;
	float m_fadeInCurve = 0.f;
	float m_fadeOutCurve = 0.f;
	//! Accumulated resample factor relative to the sample file's own rate, reapplied when the file is loaded
	double m_resampleRatio = 1.0;
	//! Accumulated time-stretch (output length / file length), reapplied when the file is loaded
	double m_stretchRatio = 1.0;

	//! When the sample file was last modified and how big it was when it was decoded, so buffers of an
	//! older version of the file are never handed to clips loading the newer one
	struct FileStamp
	{
		qint64 modified = -1;
		qint64 size = -1;
		bool valid() const { return size >= 0; }
		bool operator==(const FileStamp&) const = default;
	};
	FileStamp m_fileStamp;

	static std::function<void(float)> s_loadProgress;

	static FileStamp fileStamp(const QString& file);
	//! A buffer of @p file (as of @p stamp) with the given stretch and resample ratios that some clip still holds,
	//! so loading the same audio again (copying, pasting, duplicating) can share it instead of decoding and stretching
	static std::shared_ptr<const SampleBuffer> cachedBuffer(const QString& file, const FileStamp& stamp,
		double stretchRatio, double resampleRatio);
	//! Offer this clip's buffer to cachedBuffer(); does nothing unless it is exactly the file's audio after
	//! m_stretchRatio and m_resampleRatio
	void cacheBuffer() const;

	//! Set when the clip follows the song's tempo
	double m_sampleBpm = 0.;
	QTimer m_tempoTimer;
	std::atomic<bool> m_tempoUpdatePending = false;
	static std::atomic<bool> s_tempoUpdatesPending;
	//! Not 0 while the audio is being edited. Showing progress processes events, and the clip must not be
	//! stretched to a new tempo in the middle of that.
	int m_editDepth = 0;

	//! Change speed and pitch, leaving position and length of the clip in ticks alone
	void applySpeedAndPitch(double speed, double semitones, const std::function<void(float)>& progress);
	//! Stretch the sample to the song's tempo soon, when it has settled. Can be called from any thread.
	void scheduleTempoUpdate();
	void updateToTempo();

	//! Put the clip on the timeline so it starts on @p position and plays the sample from @p start to @p end (in ticks)
	void placeContent(tick_t position, double start, double end);
	//! Adjust the clip after its sample became @p factor times as long
	void rescaleContent(double factor);

	//! A range of the unsliced buffer. Their order is the one in the sliced buffer.
	struct Slice
	{
		std::int64_t start = 0;
		std::int64_t end = 0;
		SliceEdit edit;
		//! Length after changing the speed
		std::int64_t length() const;
		bool operator==(const Slice&) const = default;
	};
	std::vector<Slice> m_slices;
	//! Set while the sample's buffer is the result of renderSlices()
	std::shared_ptr<const SampleBuffer> m_unslicedBuffer;

	//! Split the slice at @p frame in m_slices, without rendering
	bool splitSlice(double frame);
	//! Apply m_slices to the unsliced buffer
	void renderSlices(const std::function<void(float)>& progress = {});
	//! Go back to the unsliced buffer, to change what the slices are applied to. Keeps m_slices.
	void unrenderSlices();
	//! Fit m_slices to an unsliced buffer that got stretched from @p oldSize frames
	void rescaleSlices(std::size_t oldSize);
	//! Swap in another buffer, keeping reverse and gain
	void swapBuffer(std::shared_ptr<const SampleBuffer> buffer);
	//! Keep playing the same audio after the slice edges moved from @p oldEdges
	void followSliceEdges(const std::vector<double>& oldEdges);
	static std::shared_ptr<const SampleBuffer> renderedSlices(const std::shared_ptr<const SampleBuffer>& source,
		const std::vector<Slice>& slices, const std::function<void(float)>& progress);

	//! Swap in a copy of the sample's buffer that plays at @p sampleRate, keeping reverse and gain
	void setSampleRate(sample_rate_t sampleRate);
	//! Swap in @p frames as the sample's buffer at @p sampleRate, keeping reverse and gain
	void setSampleFrames(std::vector<SampleFrame> frames, sample_rate_t sampleRate);
	//! Time-stretch the sample's buffer from the file (or the current buffer if there is no file)
	//! so it ends up @p stretchRatio times as long as the file, keeping its sample rate
	void applyStretch(double stretchRatio, const std::function<void(float)>& progress = {});

	friend class gui::SampleClipView;


signals:
	void sampleChanged();
	void wasReversed();
	void liveRecordingUpdated();
} ;


} // namespace lmms

#endif // LMMS_SAMPLE_CLIP_H
