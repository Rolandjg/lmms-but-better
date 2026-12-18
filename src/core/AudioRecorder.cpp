/*
 * AudioRecorder.cpp - full-featured DAW microphone/line-in audio recorder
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

#include "AudioRecorder.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>

#include <sndfile.h>

#include "lmmsconfig.h"

#ifdef LMMS_HAVE_SDL
#include <SDL.h>
#endif

#include "AudioBusHandle.h"
#include "AudioEngine.h"
#include "AudioResampler.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "PlayHandle.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SamplePlayHandle.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "Timeline.h"
#include "TrackContainerView.h"
#include "lmms_math.h"

namespace lmms
{

namespace detail
{

//! Lightweight PlayHandle that streams live input from the lock-free monitor ring to the mixer.
class AudioMonitorPlayHandle : public PlayHandle
{
public:
	AudioMonitorPlayHandle(
		AudioBusHandle* bus,
		LocklessRingBuffer<SampleFrame>& ring,
		std::shared_ptr<std::atomic<bool>> stopFlag,
		std::shared_ptr<std::atomic<bool>> aliveFlag,
		std::shared_ptr<std::atomic<float>> gainAtom)
		: PlayHandle(Type::PresetPreviewHandle)
		, m_reader(ring)
		, m_stopFlag(std::move(stopFlag))
		, m_aliveFlag(std::move(aliveFlag))
		, m_gain(std::move(gainAtom))
	{
		setAudioBusHandle(bus);
		setUsesBuffer(true);
		// Flush stale buffered frames so monitoring starts with minimum latency
		const auto avail = m_reader.read_space();
		if (avail > 0) { m_reader.read(avail); }
	}

	~AudioMonitorPlayHandle() override
	{
		if (m_aliveFlag) { m_aliveFlag->store(false, std::memory_order_release); }
	}

	void play(SampleFrame* buffer) override
	{
		const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();
		const float gain = m_gain ? m_gain->load(std::memory_order_relaxed) : 0.0f;

		if (isFinished() || gain <= 1e-5f)
		{
			zeroSampleFrames(buffer, fpp);
			// Keep draining so latency does not build up while muted
			const auto avail = m_reader.read_space();
			if (avail > static_cast<std::size_t>(fpp))
			{
				m_reader.read(avail - static_cast<std::size_t>(fpp));
			}
			return;
		}

		// Prevent latency drift if capture callbacks ran slightly ahead
		const auto maxQueued = static_cast<std::size_t>(fpp) * 6;
		const auto avail = m_reader.read_space();
		if (avail > maxQueued)
		{
			m_reader.read(avail - static_cast<std::size_t>(fpp) * 2);
		}

		auto seq = m_reader.read_max(static_cast<std::size_t>(fpp));
		f_cnt_t copied = 0;
		const auto first = seq.first_half_ptr();
		const auto firstLen = static_cast<f_cnt_t>(seq.first_half_size());
		for (f_cnt_t i = 0; i < firstLen && copied < fpp; ++i, ++copied)
		{
			buffer[copied] = first[i] * gain;
		}
		const auto second = seq.second_half_ptr();
		const auto secondLen = static_cast<f_cnt_t>(seq.second_half_size());
		for (f_cnt_t i = 0; i < secondLen && copied < fpp; ++i, ++copied)
		{
			buffer[copied] = second[i] * gain;
		}
		for (; copied < fpp; ++copied)
		{
			buffer[copied] = SampleFrame{0.0f, 0.0f};
		}
	}

	bool affinityMatters() const override { return true; }

	bool isFinished() const override
	{
		return !m_stopFlag || m_stopFlag->load(std::memory_order_acquire);
	}

	bool isFromTrack(const Track*) const override { return false; }

private:
	LocklessRingBufferReader<SampleFrame> m_reader;
	std::shared_ptr<std::atomic<bool>> m_stopFlag;
	std::shared_ptr<std::atomic<bool>> m_aliveFlag;
	std::shared_ptr<std::atomic<float>> m_gain;
};

} // namespace detail

namespace
{

constexpr auto ConfigSection = "audiorecorder";

inline float softLimitSample(float x)
{
	// Transparent below 0.85, smoothly saturates toward ~0.966 (-0.3 dBFS) above that
	constexpr float knee = 0.85f;
	constexpr float ceiling = 0.966f;
	const float ax = std::abs(x);
	if (ax <= knee) { return x; }
	const float over = ax - knee;
	const float headroom = ceiling - knee;
	const float shaped = knee + headroom * std::tanh(over / headroom);
	return std::copysign(shaped, x);
}

#ifdef LMMS_HAVE_SDL
void sdlCaptureCallback(void* userdata, Uint8* stream, int len)
{
	auto* recorder = static_cast<AudioRecorder*>(userdata);
	if (!recorder || !stream || len <= 0) { return; }
	const auto channels = std::max<ch_cnt_t>(1, recorder->capturedChannels());
	const auto sampleRate = std::max<sample_rate_t>(8000, recorder->capturedSampleRate());
	const auto bytesPerFrame = static_cast<int>(sizeof(float) * channels);
	if (bytesPerFrame <= 0) { return; }
	const f_cnt_t frames = len / bytesPerFrame;
	recorder->pushCapturedFrames(reinterpret_cast<const float*>(stream), frames, channels, sampleRate);
}
#endif

} // namespace

AudioRecorder::AudioRecorder(QObject* parent)
	: QObject(parent)
	, m_recordRing(std::make_unique<LocklessRingBuffer<SampleFrame>>(RecordRingFrames))
	, m_recordReader(std::make_unique<LocklessRingBufferReader<SampleFrame>>(*m_recordRing))
	, m_monitorRing(std::make_unique<LocklessRingBuffer<SampleFrame>>(MonitorRingFrames))
	, m_monitorStopFlag(std::make_shared<std::atomic<bool>>(true))
	, m_monitorAliveFlag(std::make_shared<std::atomic<bool>>(false))
	, m_monitorGainAtom(std::make_shared<std::atomic<float>>(0.7f))
{
	loadSettings();

	m_pollTimer.setInterval(30);
	connect(&m_pollTimer, &QTimer::timeout, this, &AudioRecorder::onPollTimer);

	connect(&m_countInTimer, &QTimer::timeout, this, &AudioRecorder::onCountInBeat);

	if (auto* song = Engine::getSong())
	{
		connect(song, &Song::playbackStateChanged, this, &AudioRecorder::onSongPlaybackStateChanged);
	}
}

AudioRecorder::~AudioRecorder()
{
	if (isActive())
	{
		stopRecording(true);
	}
	ensureMonitorHandle(false);
	closeInputStream();
	if (m_monitorBusHandle)
	{
		m_monitorBusHandle.reset();
	}
}

bool AudioRecorder::hasCaptureBackend()
{
#ifdef LMMS_HAVE_SDL
	return true;
#else
	return false;
#endif
}

std::vector<AudioRecorder::InputDeviceInfo> AudioRecorder::enumerateInputDevices()
{
	std::vector<InputDeviceInfo> devices;
	devices.push_back(InputDeviceInfo{QString{}, tr("[System Default Microphone]"), true});

#ifdef LMMS_HAVE_SDL
	bool tempInit = false;
	if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0)
	{
		if (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0)
		{
			tempInit = true;
		}
		else
		{
			return devices;
		}
	}

	const int count = SDL_GetNumAudioDevices(1);
	QStringList names;
	for (int i = 0; i < count; ++i)
	{
		if (const char* name = SDL_GetAudioDeviceName(i, 1))
		{
			names.append(QString::fromUtf8(name));
		}
	}
	names.sort(Qt::CaseInsensitive);
	for (const auto& name : names)
	{
		devices.push_back(InputDeviceInfo{name, name, false});
	}

	if (tempInit)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
	}
#endif // LMMS_HAVE_SDL

	return devices;
}

bool AudioRecorder::openInputStream()
{
	if (m_streamOpen.load(std::memory_order_acquire))
	{
		return true;
	}
	if (!m_hardwareCaptureEnabled)
	{
		return false;
	}

#ifdef LMMS_HAVE_SDL
	if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0)
	{
		if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0)
		{
			m_lastError = tr("Could not initialize SDL audio capture: %1").arg(QString::fromUtf8(SDL_GetError()));
			emit streamStateChanged(false, m_lastError);
			return false;
		}
		m_initializedSdlAudio = true;
	}

	SDL_AudioSpec desired{};
	desired.freq = static_cast<int>(effectiveTargetSampleRate());
	desired.format = AUDIO_F32SYS;
	desired.channels = (m_channelMode == ChannelMode::Stereo || m_channelMode == ChannelMode::MonoRight
		|| m_channelMode == ChannelMode::MonoSum) ? 2 : 1;
	desired.samples = 512;
	desired.callback = sdlCaptureCallback;
	desired.userdata = this;

	SDL_AudioSpec obtained{};
	const std::string devUtf8 = m_inputDeviceId.toStdString();
	const char* devPtr = devUtf8.empty() ? nullptr : devUtf8.c_str();
	const int allowFlags = SDL_AUDIO_ALLOW_FREQUENCY_CHANGE | SDL_AUDIO_ALLOW_CHANNELS_CHANGE;

	m_sdlDeviceId = SDL_OpenAudioDevice(devPtr, 1, &desired, &obtained, allowFlags);
	if (m_sdlDeviceId == 0 && devPtr != nullptr)
	{
		// Fallback to default device if configured device was unplugged
		m_sdlDeviceId = SDL_OpenAudioDevice(nullptr, 1, &desired, &obtained, allowFlags);
	}

	if (m_sdlDeviceId == 0)
	{
		m_lastError = tr("Could not open audio input device: %1").arg(QString::fromUtf8(SDL_GetError()));
		emit streamStateChanged(false, m_lastError);
		return false;
	}

	const sample_rate_t actualRate = obtained.freq > 0 ? static_cast<sample_rate_t>(obtained.freq) : effectiveTargetSampleRate();
	const ch_cnt_t actualChannels = obtained.channels > 0 ? static_cast<ch_cnt_t>(obtained.channels) : 1;
	m_captureSampleRate.store(actualRate, std::memory_order_release);
	m_captureChannels.store(actualChannels, std::memory_order_release);
	updateHpfCoefficients(actualRate, m_hpfCutoffHz.load(std::memory_order_relaxed));

	// Reset filter state cleanly before unpausing
	std::fill(std::begin(m_hpfX1), std::end(m_hpfX1), 0.0f);
	std::fill(std::begin(m_hpfX2), std::end(m_hpfX2), 0.0f);
	std::fill(std::begin(m_hpfY1), std::end(m_hpfY1), 0.0f);
	std::fill(std::begin(m_hpfY2), std::end(m_hpfY2), 0.0f);
	m_gateEnv = 0.0f;
	m_gateGain = 1.0f;
	m_lastError.clear();

	m_streamOpen.store(true, std::memory_order_release);
	SDL_PauseAudioDevice(m_sdlDeviceId, 0);

	if (m_monitorMode == MonitorMode::AlwaysWhenArmed)
	{
		ensureMonitorHandle(true);
	}

	emit streamStateChanged(true, QString{});
	return true;
#else
	m_lastError = tr("Audio capture backend is not available in this build.");
	emit streamStateChanged(false, m_lastError);
	return false;
#endif // LMMS_HAVE_SDL
}

void AudioRecorder::closeInputStream()
{
	ensureMonitorHandle(false);

#ifdef LMMS_HAVE_SDL
	if (m_sdlDeviceId != 0)
	{
		SDL_PauseAudioDevice(m_sdlDeviceId, 1);
		SDL_CloseAudioDevice(m_sdlDeviceId);
		m_sdlDeviceId = 0;
	}
	if (m_initializedSdlAudio)
	{
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		m_initializedSdlAudio = false;
	}
#endif

	const bool wasOpen = m_streamOpen.exchange(false, std::memory_order_acq_rel);
	m_peakLeft.store(0.0f, std::memory_order_relaxed);
	m_peakRight.store(0.0f, std::memory_order_relaxed);
	m_rmsLeft.store(0.0f, std::memory_order_relaxed);
	m_rmsRight.store(0.0f, std::memory_order_relaxed);

	if (wasOpen)
	{
		emit streamStateChanged(false, QString{});
	}
}

sample_rate_t AudioRecorder::effectiveTargetSampleRate() const
{
	if (m_requestedSampleRate > 0) { return m_requestedSampleRate; }
	if (auto* ae = Engine::audioEngine()) { return ae->outputSampleRate(); }
	return 44100;
}

double AudioRecorder::recordedSeconds() const
{
	if (m_takeSampleRate <= 0) { return 0.0; }
	return static_cast<double>(m_recordedFrames) / static_cast<double>(m_takeSampleRate);
}

void AudioRecorder::updateHpfCoefficients(sample_rate_t sampleRate, float cutoffHz)
{
	if (sampleRate < 8000) { sampleRate = 44100; }
	const double fc = std::clamp(static_cast<double>(cutoffHz), 15.0, std::min(500.0, sampleRate * 0.25));
	const double w0 = 2.0 * std::numbers::pi * fc / static_cast<double>(sampleRate);
	const double cosW0 = std::cos(w0);
	const double sinW0 = std::sin(w0);
	// 2nd-order Butterworth Q = 1 / sqrt(2)
	const double alpha = sinW0 / std::sqrt(2.0);
	const double a0 = 1.0 + alpha;
	const double b0 = ((1.0 + cosW0) * 0.5) / a0;
	const double b1 = (-(1.0 + cosW0)) / a0;
	const double b2 = ((1.0 + cosW0) * 0.5) / a0;
	const double a1 = (-2.0 * cosW0) / a0;
	const double a2 = (1.0 - alpha) / a0;

	m_hpfB0 = static_cast<float>(b0);
	m_hpfB1 = static_cast<float>(b1);
	m_hpfB2 = static_cast<float>(b2);
	m_hpfA1 = static_cast<float>(a1);
	m_hpfA2 = static_cast<float>(a2);
	m_hpfPreparedRate = sampleRate;
	m_hpfPreparedCutoff = cutoffHz;
}

void AudioRecorder::pushCapturedFrames(
	const float* interleaved, f_cnt_t frames, ch_cnt_t channels, sample_rate_t sampleRate)
{
	if (!interleaved || frames <= 0 || channels <= 0) { return; }

	if (sampleRate > 0 && sampleRate != m_captureSampleRate.load(std::memory_order_relaxed))
	{
		m_captureSampleRate.store(sampleRate, std::memory_order_release);
	}
	const float cutoffHz = m_hpfCutoffHz.load(std::memory_order_relaxed);
	const sample_rate_t effectiveRate = sampleRate >= 8000 ? sampleRate : 44100;
	if (m_hpfPreparedRate != effectiveRate || m_hpfPreparedCutoff != cutoffHz)
	{
		updateHpfCoefficients(effectiveRate, cutoffHz);
	}

	const auto chMode = static_cast<ChannelMode>(m_channelModeAtomic.load(std::memory_order_relaxed));
	const float gain = m_inputGainLinear.load(std::memory_order_relaxed);
	const bool hpfOn = m_hpfEnabled.load(std::memory_order_relaxed);
	const float b0 = m_hpfB0;
	const float b1 = m_hpfB1;
	const float b2 = m_hpfB2;
	const float a1 = m_hpfA1;
	const float a2 = m_hpfA2;
	const bool gateOn = m_gateEnabled.load(std::memory_order_relaxed);
	const float gateThresh = m_gateThresholdLinear.load(std::memory_order_relaxed);
	const bool limiterOn = m_limiterEnabled.load(std::memory_order_relaxed);
	const bool recordActive = m_captureActive.load(std::memory_order_acquire);
	const bool monitorActive = m_monitorPushActive.load(std::memory_order_acquire);

	const float sr = sampleRate > 0 ? static_cast<float>(sampleRate) : 44100.0f;
	const float envAttack = std::exp(-1.0f / (0.002f * sr));
	const float envRelease = std::exp(-1.0f / (0.080f * sr));
	const float gateOpenCoeff = 1.0f - std::exp(-1.0f / (0.004f * sr));
	const float gateCloseCoeff = 1.0f - std::exp(-1.0f / (0.120f * sr));

	float peakL = 0.0f;
	float peakR = 0.0f;
	double sumSqL = 0.0;
	double sumSqR = 0.0;
	bool blockClipped = false;

	// Process in small stack chunks to avoid heap allocation on real-time capture thread
	constexpr f_cnt_t ChunkFrames = 256;
	SampleFrame chunk[ChunkFrames];

	f_cnt_t offset = 0;
	while (offset < frames)
	{
		const f_cnt_t n = std::min(ChunkFrames, frames - offset);
		for (f_cnt_t i = 0; i < n; ++i)
		{
			const float* src = interleaved + static_cast<std::size_t>(offset + i) * channels;
			float left = src[0];
			float right = (channels >= 2) ? src[1] : left;

			switch (chMode)
			{
			case ChannelMode::MonoLeft:
				right = left;
				break;
			case ChannelMode::MonoRight:
				left = right;
				break;
			case ChannelMode::MonoSum:
			{
				const float sum = 0.5f * (left + right);
				left = sum;
				right = sum;
				break;
			}
			case ChannelMode::Stereo:
				break;
			}

			// 1. Input gain
			left *= gain;
			right *= gain;

			// 2. 2nd-order Butterworth High-Pass Filter (rumble & DC removal)
			if (hpfOn)
			{
				const float outL = b0 * left + b1 * m_hpfX1[0] + b2 * m_hpfX2[0] - a1 * m_hpfY1[0] - a2 * m_hpfY2[0];
				m_hpfX2[0] = m_hpfX1[0];
				m_hpfX1[0] = left;
				m_hpfY2[0] = m_hpfY1[0];
				m_hpfY1[0] = outL;
				left = outL;

				const float outR = b0 * right + b1 * m_hpfX1[1] + b2 * m_hpfX2[1] - a1 * m_hpfY1[1] - a2 * m_hpfY2[1];
				m_hpfX2[1] = m_hpfX1[1];
				m_hpfX1[1] = right;
				m_hpfY2[1] = m_hpfY1[1];
				m_hpfY1[1] = outR;
				right = outR;
			}

			// 3. Smooth Noise Gate
			if (gateOn)
			{
				const float level = std::max(std::abs(left), std::abs(right));
				const float envCoeff = (level > m_gateEnv) ? envAttack : envRelease;
				m_gateEnv = envCoeff * m_gateEnv + (1.0f - envCoeff) * level;

				const float targetGain = (m_gateEnv >= gateThresh) ? 1.0f : 0.0f;
				const float smoothCoeff = (targetGain > m_gateGain) ? gateOpenCoeff : gateCloseCoeff;
				m_gateGain += smoothCoeff * (targetGain - m_gateGain);
				left *= m_gateGain;
				right *= m_gateGain;
			}

			// 4. Optional Soft Limiter / Clip Guard
			if (limiterOn)
			{
				left = softLimitSample(left);
				right = softLimitSample(right);
			}

			const float absL = std::abs(left);
			const float absR = std::abs(right);
			if (absL >= 0.995f || absR >= 0.995f) { blockClipped = true; }
			if (absL > peakL) { peakL = absL; }
			if (absR > peakR) { peakR = absR; }
			sumSqL += static_cast<double>(left) * left;
			sumSqR += static_cast<double>(right) * right;

			chunk[i] = SampleFrame{left, right};
			m_scopeBuffer.push(left, right);
		}

		if (recordActive && m_recordRing)
		{
			m_recordRing->write(chunk, static_cast<std::size_t>(n));
		}
		if (monitorActive && m_monitorRing)
		{
			m_monitorRing->write(chunk, static_cast<std::size_t>(n));
		}

		offset += n;
	}

	m_peakLeft.store(peakL, std::memory_order_relaxed);
	m_peakRight.store(peakR, std::memory_order_relaxed);
	m_rmsLeft.store(static_cast<float>(std::sqrt(sumSqL / frames)), std::memory_order_relaxed);
	m_rmsRight.store(static_cast<float>(std::sqrt(sumSqR / frames)), std::memory_order_relaxed);
	if (blockClipped)
	{
		m_clipped.store(true, std::memory_order_relaxed);
	}
}

bool AudioRecorder::startRecording()
{
	return startRecording(m_recordingMode);
}

bool AudioRecorder::startRecording(RecordingMode overrideMode)
{
	if (isActive())
	{
		stopRecording(false);
		return false;
	}

	// Open the capture stream if not already running (unless test injected frames without hardware stream)
	if (!m_streamOpen.load(std::memory_order_acquire) && hasCaptureBackend())
	{
		openInputStream();
	}

	m_activeMode = overrideMode;
	m_punchArmed = false;

	auto* song = Engine::getSong();
	TimePos startPos(0);
	if (song)
	{
		startPos = song->getPlayPos(Song::PlayMode::Song);
	}

	// Punch-in / Punch-out uses the Song Editor's loop points
	if (m_activeMode == RecordingMode::PunchInOutLoop && song)
	{
		const auto& tl = song->getTimeline(Song::PlayMode::Song);
		if (tl.loopEnd() > tl.loopBegin())
		{
			m_punchBegin = tl.loopBegin();
			m_punchEnd = tl.loopEnd();
			m_punchArmed = true;
			// Start playback at pre-roll (countInBars before loopBegin, clamped to 0)
			const int preRollTicks = std::max(0, m_countInBars) * song->ticksPerBar();
			const int preRollStart = std::max(0, m_punchBegin.getTicks() - preRollTicks);
			song->setPlayPos(preRollStart, Song::PlayMode::Song);

			if (m_metronomeDuringRecord)
			{
				m_prevMetronomeActive = song->metronome().active();
				m_restoreMetronomeState = true;
				song->metronome().setActive(true);
			}

			// Start song playback; onPollTimer watches for playhead crossing m_punchBegin
			song->playSong();
			setState(State::WaitingForSignal);
			m_pollTimer.start();
			return true;
		}
		else
		{
			// No valid loop points set -> gracefully fall back to overdub at playhead
			m_activeMode = RecordingMode::OverdubWithSong;
		}
	}

	// Threshold auto-start: arm and wait for signal above m_thresholdStartDb
	if (m_thresholdStartEnabled)
	{
		m_recordingStartPos = startPos;
		setState(State::WaitingForSignal);
		m_pollTimer.start();
		return true;
	}

	// Count-in pre-roll before recording starts
	if (m_countInBars > 0 && song)
	{
		m_recordingStartPos = startPos;
		m_countInBeatsPerBar = std::max(1, song->getTimeSigModel().getNumerator());
		m_countInTotalBeats = m_countInBars * m_countInBeatsPerBar;
		m_countInBeatsRemaining = m_countInTotalBeats;

		const double bpm = std::max(10.0, static_cast<double>(song->getTempo()));
		const double den = std::max(1.0, static_cast<double>(song->getTimeSigModel().getDenominator()));
		const int beatMs = std::max(80, static_cast<int>(std::lround((60000.0 / bpm) * (4.0 / den))));

		setState(State::CountIn);
		playCountInClick(true);
		emit countInUpdated(m_countInBeatsRemaining, m_countInTotalBeats);
		m_countInTimer.start(beatMs);
		m_pollTimer.start();
		return true;
	}

	beginActualRecording(startPos);
	return true;
}

void AudioRecorder::onCountInBeat()
{
	if (m_state != State::CountIn)
	{
		m_countInTimer.stop();
		return;
	}

	--m_countInBeatsRemaining;
	if (m_countInBeatsRemaining <= 0)
	{
		m_countInTimer.stop();
		emit countInUpdated(0, m_countInTotalBeats);
		beginActualRecording(m_recordingStartPos);
		return;
	}

	const int beatsElapsed = m_countInTotalBeats - m_countInBeatsRemaining;
	const bool accent = (beatsElapsed % std::max(1, m_countInBeatsPerBar)) == 0;
	playCountInClick(accent);
	emit countInUpdated(m_countInBeatsRemaining, m_countInTotalBeats);
}

void AudioRecorder::playCountInClick(bool accent)
{
	if (!Engine::audioEngine()) { return; }
	auto* handle = new SamplePlayHandle(accent ? "misc/metronome02.ogg" : "misc/metronome01.ogg");
	Engine::audioEngine()->addPlayHandle(handle);
}

void AudioRecorder::beginActualRecording(TimePos startPos)
{
	m_countInTimer.stop();

	// Drain any stale frames from the lock-free capture ring
	if (m_recordReader)
	{
		const auto stale = m_recordReader->read_space();
		if (stale > 0) { m_recordReader->read(stale); }
	}

	m_takeSampleRate = effectiveTargetSampleRate();
	m_recordedFrames = 0;
	m_takePeakLinear = 0.0f;
	m_recordedBuffer.clear();
	m_recordedBuffer.reserve(static_cast<std::size_t>(m_takeSampleRate) * 30);
	m_livePeaks.clear();
	m_currentBucket = LivePeakBucket{};
	m_currentBucketFrames = 0;
	m_recordingStartPos = startPos;

	// Create or resolve target SampleTrack and live-updating SampleClip
	m_createdTrackForTake = false;
	m_activeTrack = resolveOrCreateTargetTrack();
	if (m_activeTrack)
	{
		auto* clip = new SampleClip(m_activeTrack);
		clip->setName(nextTakeName());
		clip->movePosition(startPos);
		clip->beginLiveRecording(m_takeSampleRate);
		m_activeClip = clip;
	}

	auto* song = Engine::getSong();
	if (song && m_activeMode == RecordingMode::OverdubWithSong)
	{
		if (m_metronomeDuringRecord)
		{
			m_prevMetronomeActive = song->metronome().active();
			m_restoreMetronomeState = true;
			song->metronome().setActive(true);
		}
		if (!song->isPlaying())
		{
			song->setPlayPos(startPos.getTicks(), Song::PlayMode::Song);
			song->playAndRecord();
		}
		else
		{
			song->record();
		}
	}

	// Enable real-time ring writing
	m_captureActive.store(true, std::memory_order_release);

	if (m_monitorMode == MonitorMode::WhileRecording || m_monitorMode == MonitorMode::AlwaysWhenArmed)
	{
		ensureMonitorHandle(true);
	}

	setState(State::Recording);
	m_pollTimer.start();
}

void AudioRecorder::togglePauseRecording()
{
	if (m_state == State::Recording && m_activeMode == RecordingMode::Standalone)
	{
		processCapturedData();
		m_captureActive.store(false, std::memory_order_release);
		setState(State::Paused);
	}
	else if (m_state == State::Paused)
	{
		// Drain anything received while paused
		if (m_recordReader)
		{
			const auto stale = m_recordReader->read_space();
			if (stale > 0) { m_recordReader->read(stale); }
		}
		m_captureActive.store(true, std::memory_order_release);
		setState(State::Recording);
	}
}

void AudioRecorder::cancelRecording()
{
	stopRecording(true);
}

void AudioRecorder::stopRecording(bool discard)
{
	if (m_state == State::Idle) { return; }

	m_countInTimer.stop();
	m_pollTimer.stop();
	m_captureActive.store(false, std::memory_order_release);

	const bool wasRecording = (m_state == State::Recording || m_state == State::Paused);
	if (wasRecording)
	{
		// Drain final samples from the ring
		processCapturedData();
	}

	if (m_monitorMode == MonitorMode::WhileRecording)
	{
		ensureMonitorHandle(false);
	}

	auto* song = Engine::getSong();
	if (m_restoreMetronomeState && song)
	{
		song->metronome().setActive(m_prevMetronomeActive);
		m_restoreMetronomeState = false;
	}

	if (song && (m_activeMode == RecordingMode::OverdubWithSong || m_activeMode == RecordingMode::PunchInOutLoop)
		&& song->isPlaying())
	{
		song->stop();
	}

	if (wasRecording)
	{
		finalizeRecording(discard);
	}
	else
	{
		m_punchArmed = false;
		setState(State::Idle);
	}
}

void AudioRecorder::finalizeRecording(bool discard)
{
	m_punchArmed = false;

	// Flush any partial peak bucket
	if (m_currentBucketFrames > 0)
	{
		m_livePeaks.push_back(m_currentBucket);
		m_currentBucket = LivePeakBucket{};
		m_currentBucketFrames = 0;
	}

	QPointer<SampleClip> clip = m_activeClip;
	QPointer<SampleTrack> track = m_activeTrack;
	const bool createdTrack = m_createdTrackForTake;
	m_activeClip.clear();
	m_activeTrack.clear();
	m_createdTrackForTake = false;

	if (discard || m_recordedBuffer.empty())
	{
		if (clip)
		{
			clip->finishLiveRecording();
			delete clip.data();
		}
		if (createdTrack && track && track->numOfClips() == 0)
		{
			if (auto* song = Engine::getSong())
			{
				song->removeTrack(track);
			}
			delete track.data();
		}
		m_recordedBuffer.clear();
		m_livePeaks.clear();
		m_recordedFrames = 0;
		setState(State::Idle);
		return;
	}

	// Post-process: latency compensation trim, optional silence trim, optional peak normalization
	postProcessBuffer(m_recordedBuffer, m_takeSampleRate, m_latencyCompensationMs, m_autoTrimSilence, m_autoNormalize);

	if (m_recordedBuffer.empty())
	{
		if (clip)
		{
			clip->finishLiveRecording();
			delete clip.data();
		}
		m_livePeaks.clear();
		m_recordedFrames = 0;
		setState(State::Idle);
		return;
	}

	// Recompute post-processed peak
	float finalPeak = 0.0f;
	for (const auto& f : m_recordedBuffer)
	{
		finalPeak = std::max(finalPeak, std::max(std::abs(f.left()), std::abs(f.right())));
	}

	const QString takeName = clip ? clip->name() : nextTakeName();
	const QString wavPath = generateTakeFilePath(takeName);
	const QString writeErr = writeWavFile(wavPath, m_recordedBuffer, m_takeSampleRate, m_bitDepth);
	const f_cnt_t finalFrames = static_cast<f_cnt_t>(m_recordedBuffer.size());

	if (clip)
	{
		clip->finishLiveRecording();
		if (writeErr.isEmpty() && QFileInfo::exists(wavPath))
		{
			clip->setSampleFile(wavPath);
		}
		else
		{
			auto sb = std::make_shared<const SampleBuffer>(m_recordedBuffer, static_cast<int>(m_takeSampleRate));
			clip->setSampleBuffer(std::move(sb));
		}
		clip->setName(takeName);
		clip->updateLength();
	}

	RecordedTake take;
	take.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	take.name = takeName;
	take.filePath = writeErr.isEmpty() ? wavPath : QString{};
	take.track = track;
	take.clip = clip;
	take.startPos = m_recordingStartPos;
	take.sampleRate = m_takeSampleRate;
	take.bitDepth = m_bitDepth;
	take.frameCount = finalFrames;
	take.peakLinear = finalPeak;
	take.timestamp = QDateTime::currentDateTime();

	m_takes.push_back(take);
	++m_takeCounter;

	m_recordedBuffer.clear();
	m_recordedBuffer.shrink_to_fit();
	m_livePeaks.clear();
	m_recordedFrames = 0;

	if (auto* song = Engine::getSong())
	{
		song->setModified();
	}

	setState(State::Idle);
	emit takeFinished(take);
	emit takesChanged();
}

void AudioRecorder::onPollTimer()
{
	if (m_state == State::WaitingForSignal)
	{
		auto* song = Engine::getSong();
		if (m_punchArmed && song)
		{
			if (!song->isPlaying())
			{
				stopRecording(true);
				return;
			}
			const auto pos = song->getPlayPos(Song::PlayMode::Song);
			if (pos >= m_punchBegin && pos < m_punchEnd)
			{
				beginActualRecording(m_punchBegin);
			}
			return;
		}

		// Threshold auto-start mode
		const float peak = std::max(peakLeft(), peakRight());
		const float thresholdLin = dbfsToAmp(m_thresholdStartDb);
		if (peak >= thresholdLin)
		{
			beginActualRecording(m_recordingStartPos);
		}
		return;
	}

	if (m_state == State::Recording)
	{
		processCapturedData();

		// Check punch-out boundary
		if (m_punchArmed)
		{
			if (auto* song = Engine::getSong())
			{
				const auto pos = song->getPlayPos(Song::PlayMode::Song);
				if (!song->isPlaying() || pos >= m_punchEnd || pos < m_punchBegin)
				{
					stopRecording(false);
					return;
				}
			}
		}
	}
}

void AudioRecorder::onSongPlaybackStateChanged()
{
	auto* song = Engine::getSong();
	if (!song) { return; }
	if ((m_state == State::Recording || m_state == State::WaitingForSignal)
		&& (m_activeMode == RecordingMode::OverdubWithSong || m_activeMode == RecordingMode::PunchInOutLoop)
		&& !song->isPlaying())
	{
		stopRecording(false);
	}
}

void AudioRecorder::processCapturedData()
{
	if (!m_recordReader) { return; }
	const auto avail = m_recordReader->read_space();
	if (avail == 0) { return; }

	std::vector<SampleFrame> incoming;
	incoming.reserve(avail);
	auto seq = m_recordReader->read_max(avail);
	if (seq.first_half_size() > 0)
	{
		incoming.insert(incoming.end(), seq.first_half_ptr(), seq.first_half_ptr() + seq.first_half_size());
	}
	if (seq.second_half_size() > 0)
	{
		incoming.insert(incoming.end(), seq.second_half_ptr(), seq.second_half_ptr() + seq.second_half_size());
	}
	if (incoming.empty()) { return; }

	const sample_rate_t inRate = m_captureSampleRate.load(std::memory_order_acquire);
	const sample_rate_t outRate = m_takeSampleRate > 0 ? m_takeSampleRate : effectiveTargetSampleRate();

	if (inRate > 0 && outRate > 0 && inRate != outRate)
	{
		if (!m_resampler || m_resamplerInRate != inRate || m_resamplerOutRate != outRate)
		{
			m_resampler = std::make_unique<AudioResampler>(AudioResampler::Mode::SincFastest, 2);
			m_resampler->setRatio(inRate, outRate);
			m_resamplerInRate = inRate;
			m_resamplerOutRate = outRate;
		}
		const double ratio = static_cast<double>(outRate) / static_cast<double>(inRate);
		const f_cnt_t outCap = static_cast<f_cnt_t>(std::ceil(incoming.size() * ratio)) + 16;
		std::vector<SampleFrame> resampled(static_cast<std::size_t>(outCap));
		auto inView = InterleavedBufferView<const float>(
			reinterpret_cast<const float*>(incoming.data()), 2, static_cast<f_cnt_t>(incoming.size()));
		auto outView = InterleavedBufferView<float>(
			reinterpret_cast<float*>(resampled.data()), 2, outCap);
		const auto res = m_resampler->process(inView, outView);
		appendLiveFrames(resampled.data(), res.outputFramesGenerated);
	}
	else
	{
		appendLiveFrames(incoming.data(), static_cast<f_cnt_t>(incoming.size()));
	}
}

void AudioRecorder::appendLiveFrames(const SampleFrame* frames, f_cnt_t count)
{
	if (!frames || count <= 0) { return; }

	m_recordedBuffer.insert(m_recordedBuffer.end(), frames, frames + count);
	m_recordedFrames += count;

	std::vector<SampleClip::LivePeak> newClipPeaks;
	newClipPeaks.reserve(static_cast<std::size_t>(count / FramesPerPeakBucket) + 2);

	for (f_cnt_t i = 0; i < count; ++i)
	{
		const float lo = std::min(frames[i].left(), frames[i].right());
		const float hi = std::max(frames[i].left(), frames[i].right());
		m_takePeakLinear = std::max(m_takePeakLinear, std::max(std::abs(lo), std::abs(hi)));

		if (m_currentBucketFrames == 0)
		{
			m_currentBucket.min = lo;
			m_currentBucket.max = hi;
		}
		else
		{
			m_currentBucket.min = std::min(m_currentBucket.min, lo);
			m_currentBucket.max = std::max(m_currentBucket.max, hi);
		}
		++m_currentBucketFrames;

		if (m_currentBucketFrames >= FramesPerPeakBucket)
		{
			m_livePeaks.push_back(m_currentBucket);
			newClipPeaks.push_back(SampleClip::LivePeak{m_currentBucket.min, m_currentBucket.max});
			m_currentBucket = LivePeakBucket{};
			m_currentBucketFrames = 0;
		}
	}

	if (m_activeClip)
	{
		m_activeClip->appendLivePeaks(newClipPeaks.data(), newClipPeaks.size(), m_recordedFrames);
	}

	emit recordingProgress(m_recordedFrames, recordedSeconds());
}

SampleTrack* AudioRecorder::resolveOrCreateTargetTrack()
{
	auto* song = Engine::getSong();
	if (!song) { return nullptr; }

	// 1. Explicit target track if still valid and in the song
	if (m_selectedTrack)
	{
		const auto& tracks = song->tracks();
		if (std::find(tracks.begin(), tracks.end(), m_selectedTrack.data()) != tracks.end())
		{
			return m_selectedTrack.data();
		}
		m_selectedTrack.clear();
	}

	// 2. First record-armed SampleTrack in the song
	for (auto* track : song->tracks())
	{
		if (auto* st = dynamic_cast<SampleTrack*>(track); st && st->isRecordArmed())
		{
			return st;
		}
	}

	// 3. Auto-create a new SampleTrack in the Song Editor
	auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
	if (track)
	{
		int recTrackIdx = 1;
		for (auto* t : song->tracks())
		{
			if (dynamic_cast<SampleTrack*>(t)) { ++recTrackIdx; }
		}
		track->setName(tr("Audio %1").arg(recTrackIdx - 1));
		track->setRecordArmed(true);
		m_createdTrackForTake = true;
	}
	return track;
}

QString AudioRecorder::resolvedRecordingsDirectory() const
{
	if (!m_recordingsDir.isEmpty())
	{
		QDir dir(m_recordingsDir);
		if (dir.exists() || dir.mkpath(".")) { return dir.absolutePath(); }
	}

	if (auto* song = Engine::getSong(); song && !song->projectFileName().isEmpty())
	{
		const QDir projDir = QFileInfo(song->projectFileName()).absoluteDir();
		const QDir recDir(projDir.filePath(QStringLiteral("recordings")));
		if (recDir.exists() || recDir.mkpath(".")) { return recDir.absolutePath(); }
	}

	const QDir fallback(QDir(ConfigManager::inst()->userSamplesDir()).filePath(QStringLiteral("Recordings")));
	fallback.mkpath(".");
	return fallback.absolutePath();
}

QString AudioRecorder::nextTakeName() const
{
	const QString prefix = m_takeNamePrefix.trimmed().isEmpty() ? QStringLiteral("Rec") : m_takeNamePrefix.trimmed();
	return QStringLiteral("%1_%2").arg(prefix).arg(m_takeCounter + 1, 2, 10, QChar('0'));
}

QString AudioRecorder::generateTakeFilePath(const QString& takeName) const
{
	QString clean = takeName;
	clean.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_-]+")), QStringLiteral("_"));
	clean = clean.left(60);
	if (clean.isEmpty()) { clean = QStringLiteral("Rec"); }

	const QDir dir(resolvedRecordingsDirectory());
	dir.mkpath(".");
	const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
	QString path = dir.filePath(QStringLiteral("%1-%2.wav").arg(clean, stamp));
	int suffix = 1;
	while (QFileInfo::exists(path))
	{
		path = dir.filePath(QStringLiteral("%1-%2-%3.wav").arg(clean, stamp).arg(++suffix));
	}
	return path;
}

QString AudioRecorder::writeWavFile(
	const QString& filePath, const std::vector<SampleFrame>& frames, sample_rate_t sampleRate, BitDepth bitDepth)
{
	if (frames.empty()) { return tr("No audio frames to write."); }

	QFileInfo info(filePath);
	info.dir().mkpath(".");

	SF_INFO sfInfo{};
	sfInfo.samplerate = static_cast<int>(sampleRate > 0 ? sampleRate : 44100);
	sfInfo.channels = 2;
	sfInfo.format = SF_FORMAT_WAV;
	switch (bitDepth)
	{
	case BitDepth::Int16:
		sfInfo.format |= SF_FORMAT_PCM_16;
		break;
	case BitDepth::Int24:
		sfInfo.format |= SF_FORMAT_PCM_24;
		break;
	case BitDepth::Float32:
		sfInfo.format |= SF_FORMAT_FLOAT;
		break;
	}

	const QByteArray pathBytes = QFile::encodeName(filePath);
	SNDFILE* sf = sf_open(pathBytes.constData(), SFM_WRITE, &sfInfo);
	if (!sf)
	{
		return tr("Could not open WAV file for writing: %1").arg(QString::fromUtf8(sf_strerror(nullptr)));
	}

	sf_command(sf, SFC_SET_CLIPPING, nullptr, SF_TRUE);
	sf_set_string(sf, SF_STR_SOFTWARE, "LMMS");

	// SampleFrame is tightly packed 2 floats (left, right)
	std::vector<float> interleaved(frames.size() * 2);
	for (std::size_t i = 0; i < frames.size(); ++i)
	{
		interleaved[i * 2] = frames[i].left();
		interleaved[i * 2 + 1] = frames[i].right();
	}

	const sf_count_t written = sf_writef_float(sf, interleaved.data(), static_cast<sf_count_t>(frames.size()));
	sf_close(sf);

	if (written != static_cast<sf_count_t>(frames.size()))
	{
		return tr("Incomplete write to WAV file.");
	}
	return QString{};
}

void AudioRecorder::postProcessBuffer(
	std::vector<SampleFrame>& frames, sample_rate_t sampleRate, double latencyCompMs, bool trimSilence, bool normalize)
{
	if (frames.empty()) { return; }

	// 1. Latency compensation: trim initial round-trip delay frames safely
	if (latencyCompMs > 0.0 && sampleRate > 0)
	{
		const auto trimFrames = static_cast<std::size_t>(
			std::llround((latencyCompMs * 0.001) * static_cast<double>(sampleRate)));
		if (trimFrames > 0 && trimFrames < frames.size())
		{
			frames.erase(frames.begin(), frames.begin() + static_cast<std::ptrdiff_t>(trimFrames));
		}
	}

	// 2. Optional silence trim (leading & trailing frames below -54 dBFS, keeping a tiny 10ms fade pad)
	if (trimSilence && !frames.empty())
	{
		const float silenceThresh = dbfsToAmp(-54.0f);
		const std::size_t padFrames = static_cast<std::size_t>(std::max<sample_rate_t>(1, sampleRate) * 0.01);
		std::size_t first = 0;
		while (first < frames.size()
			&& std::max(std::abs(frames[first].left()), std::abs(frames[first].right())) < silenceThresh)
		{
			++first;
		}
		if (first < frames.size())
		{
			std::size_t last = frames.size() - 1;
			while (last > first
				&& std::max(std::abs(frames[last].left()), std::abs(frames[last].right())) < silenceThresh)
			{
				--last;
			}
			const std::size_t startIdx = (first > padFrames) ? (first - padFrames) : 0;
			const std::size_t endIdx = std::min(frames.size(), last + 1 + padFrames);
			if (endIdx < frames.size())
			{
				frames.erase(frames.begin() + static_cast<std::ptrdiff_t>(endIdx), frames.end());
			}
			if (startIdx > 0)
			{
				frames.erase(frames.begin(), frames.begin() + static_cast<std::ptrdiff_t>(startIdx));
			}
		}
	}

	// 3. Optional peak normalization to -0.5 dBFS
	if (normalize && !frames.empty())
	{
		float peak = 0.0f;
		for (const auto& f : frames)
		{
			peak = std::max(peak, std::max(std::abs(f.left()), std::abs(f.right())));
		}
		if (peak > 1e-6f)
		{
			const float target = dbfsToAmp(-0.5f);
			const float scale = target / peak;
			for (auto& f : frames)
			{
				f *= scale;
			}
		}
	}
}

void AudioRecorder::ensureMonitorHandle(bool shouldMonitor)
{
	auto* ae = Engine::audioEngine();
	if (!shouldMonitor || !ae)
	{
		m_monitorPushActive.store(false, std::memory_order_release);
		if (m_monitorStopFlag)
		{
			m_monitorStopFlag->store(true, std::memory_order_release);
		}
		if (m_monitorPlayHandle && ae)
		{
			// AudioMonitorPlayHandle has GUI-thread affinity, so removePlayHandle()
			// synchronously removes and deletes it under AudioEngine's change mutex
			// before m_monitorBusHandle or m_monitorRing can be destroyed.
			ae->removePlayHandle(m_monitorPlayHandle);
		}
		m_monitorPlayHandle = nullptr;
		return;
	}

	if (!m_monitorBusHandle)
	{
		m_monitorBusHandle = std::make_unique<AudioBusHandle>(tr("Audio Input Monitor"), false);
	}
	if (m_activeTrack)
	{
		m_monitorBusHandle->setNextMixerChannel(m_activeTrack->mixerChannelModel()->value());
	}
	else if (m_selectedTrack)
	{
		m_monitorBusHandle->setNextMixerChannel(m_selectedTrack->mixerChannelModel()->value());
	}
	else
	{
		m_monitorBusHandle->setNextMixerChannel(0);
	}

	m_monitorPushActive.store(true, std::memory_order_release);
	const bool alive = m_monitorPlayHandle != nullptr
		&& m_monitorAliveFlag && m_monitorAliveFlag->load(std::memory_order_acquire);
	const bool stopped = !m_monitorStopFlag || m_monitorStopFlag->load(std::memory_order_acquire);
	if (!alive || stopped)
	{
		if (m_monitorPlayHandle)
		{
			ae->removePlayHandle(m_monitorPlayHandle);
			m_monitorPlayHandle = nullptr;
		}
		m_monitorStopFlag = std::make_shared<std::atomic<bool>>(false);
		m_monitorAliveFlag = std::make_shared<std::atomic<bool>>(true);
		auto* handle = new detail::AudioMonitorPlayHandle(
			m_monitorBusHandle.get(), *m_monitorRing, m_monitorStopFlag, m_monitorAliveFlag, m_monitorGainAtom);
		if (ae->addPlayHandle(handle))
		{
			m_monitorPlayHandle = handle;
		}
		else
		{
			m_monitorAliveFlag->store(false, std::memory_order_release);
		}
	}
}

bool AudioRecorder::undoLastTake()
{
	if (m_takes.empty()) { return false; }
	return deleteTake(m_takes.back().id, false);
}

bool AudioRecorder::deleteTake(const QString& takeId, bool deleteFileFromDisk)
{
	auto it = std::find_if(m_takes.begin(), m_takes.end(),
		[&](const RecordedTake& t) { return t.id == takeId; });
	if (it == m_takes.end()) { return false; }

	if (it->clip)
	{
		delete it->clip.data();
	}
	if (deleteFileFromDisk && !it->filePath.isEmpty())
	{
		QFile::remove(it->filePath);
	}
	m_takes.erase(it);
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit takesChanged();
	return true;
}

bool AudioRecorder::normalizeTake(const QString& takeId)
{
	auto it = std::find_if(m_takes.begin(), m_takes.end(),
		[&](const RecordedTake& t) { return t.id == takeId; });
	if (it == m_takes.end() || !it->clip) { return false; }

	it->clip->addJournalCheckPoint();
	it->clip->normalize(dbfsToAmp(-0.5f));
	it->peakLinear = dbfsToAmp(-0.5f);
	emit takesChanged();
	return true;
}

SampleClip* AudioRecorder::reinsertTakeAtPlayhead(const QString& takeId)
{
	auto it = std::find_if(m_takes.begin(), m_takes.end(),
		[&](const RecordedTake& t) { return t.id == takeId; });
	if (it == m_takes.end() || it->filePath.isEmpty() || !QFileInfo::exists(it->filePath)) { return nullptr; }

	auto* song = Engine::getSong();
	SampleTrack* track = it->track ? it->track.data() : resolveOrCreateTargetTrack();
	if (!track || !song) { return nullptr; }

	auto* clip = new SampleClip(track);
	clip->setSampleFile(it->filePath);
	clip->setName(it->name);
	clip->movePosition(song->getPlayPos(Song::PlayMode::Song));
	song->setModified();
	return clip;
}

void AudioRecorder::setState(State newState)
{
	if (m_state == newState) { return; }
	m_state = newState;
	emit stateChanged(newState);
}

// Configuration setters

void AudioRecorder::setInputDeviceId(const QString& id)
{
	if (m_inputDeviceId == id) { return; }
	m_inputDeviceId = id;
	saveSettings();
	if (m_streamOpen.load(std::memory_order_acquire) && !isActive())
	{
		closeInputStream();
		openInputStream();
	}
	emit settingsChanged();
}

void AudioRecorder::setChannelMode(ChannelMode mode)
{
	if (m_channelMode == mode) { return; }
	m_channelMode = mode;
	m_channelModeAtomic.store(static_cast<int>(mode), std::memory_order_relaxed);
	saveSettings();
	if (m_streamOpen.load(std::memory_order_acquire) && !isActive())
	{
		closeInputStream();
		openInputStream();
	}
	emit settingsChanged();
}

void AudioRecorder::setRequestedSampleRate(sample_rate_t sr)
{
	if (m_requestedSampleRate == sr) { return; }
	m_requestedSampleRate = sr;
	saveSettings();
	if (m_streamOpen.load(std::memory_order_acquire) && !isActive())
	{
		closeInputStream();
		openInputStream();
	}
	emit settingsChanged();
}

void AudioRecorder::setBitDepth(BitDepth depth)
{
	if (m_bitDepth == depth) { return; }
	m_bitDepth = depth;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setRecordingMode(RecordingMode mode)
{
	if (m_recordingMode == mode) { return; }
	m_recordingMode = mode;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setMonitorMode(MonitorMode mode)
{
	if (m_monitorMode == mode) { return; }
	m_monitorMode = mode;
	saveSettings();

	const bool shouldMonitor = (mode == MonitorMode::AlwaysWhenArmed && m_streamOpen.load(std::memory_order_acquire))
		|| (mode == MonitorMode::WhileRecording && m_state == State::Recording);
	ensureMonitorHandle(shouldMonitor);
	emit settingsChanged();
}

void AudioRecorder::setMonitorVolume(float linearGain)
{
	const float clamped = std::clamp(linearGain, 0.0f, 1.5f);
	m_monitorVolume.store(clamped, std::memory_order_relaxed);
	if (m_monitorGainAtom) { m_monitorGainAtom->store(clamped, std::memory_order_relaxed); }
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setInputGainDb(float db)
{
	m_inputGainDb = std::clamp(db, -24.0f, 24.0f);
	m_inputGainLinear.store(dbfsToAmp(m_inputGainDb), std::memory_order_relaxed);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setHighPassEnabled(bool enabled)
{
	m_hpfEnabled.store(enabled, std::memory_order_relaxed);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setHighPassCutoffHz(float hz)
{
	m_hpfCutoffHz.store(std::clamp(hz, 20.0f, 250.0f), std::memory_order_relaxed);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setNoiseGateEnabled(bool enabled)
{
	m_gateEnabled.store(enabled, std::memory_order_relaxed);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setNoiseGateThresholdDb(float db)
{
	m_gateThresholdDb = std::clamp(db, -60.0f, -10.0f);
	m_gateThresholdLinear.store(dbfsToAmp(m_gateThresholdDb), std::memory_order_relaxed);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setSoftLimiterEnabled(bool enabled)
{
	m_limiterEnabled.store(enabled, std::memory_order_relaxed);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setCountInBars(int bars)
{
	m_countInBars = std::clamp(bars, 0, 8);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setMetronomeDuringRecord(bool enabled)
{
	m_metronomeDuringRecord = enabled;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setThresholdStartEnabled(bool enabled)
{
	m_thresholdStartEnabled = enabled;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setThresholdStartDb(float db)
{
	m_thresholdStartDb = std::clamp(db, -54.0f, -6.0f);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setLatencyCompensationMs(double ms)
{
	m_latencyCompensationMs = std::clamp(ms, 0.0, 250.0);
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setAutoNormalize(bool enabled)
{
	m_autoNormalize = enabled;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setAutoTrimSilence(bool enabled)
{
	m_autoTrimSilence = enabled;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setTakeNamePrefix(const QString& prefix)
{
	m_takeNamePrefix = prefix;
	saveSettings();
	emit settingsChanged();
}

void AudioRecorder::setRecordingsDirectory(const QString& dir)
{
	m_recordingsDir = dir;
	saveSettings();
	emit settingsChanged();
}

SampleTrack* AudioRecorder::activeTargetTrack() const
{
	return m_activeTrack.data();
}

SampleClip* AudioRecorder::activeRecordingClip() const
{
	return m_activeClip.data();
}

SampleTrack* AudioRecorder::selectedTargetTrack() const
{
	return m_selectedTrack.data();
}

void AudioRecorder::setSelectedTargetTrack(SampleTrack* track)
{
	if (m_selectedTrack == track) { return; }
	m_selectedTrack = track;
	if (m_monitorBusHandle && track)
	{
		m_monitorBusHandle->setNextMixerChannel(track->mixerChannelModel()->value());
	}
	emit settingsChanged();
}

void AudioRecorder::loadSettings()
{
	auto* cfg = ConfigManager::inst();
	if (!cfg) { return; }

	m_inputDeviceId = cfg->value(ConfigSection, "device");
	m_channelMode = static_cast<ChannelMode>(
		std::clamp(cfg->value(ConfigSection, "channelmode", "0").toInt(), 0, 3));
	m_channelModeAtomic.store(static_cast<int>(m_channelMode), std::memory_order_relaxed);
	m_requestedSampleRate = static_cast<sample_rate_t>(
		std::max(0, cfg->value(ConfigSection, "samplerate", "0").toInt()));
	m_bitDepth = static_cast<BitDepth>(
		std::clamp(cfg->value(ConfigSection, "bitdepth", "1").toInt(), 0, 2));
	m_recordingMode = static_cast<RecordingMode>(
		std::clamp(cfg->value(ConfigSection, "recordingmode", "0").toInt(), 0, 2));
	m_monitorMode = static_cast<MonitorMode>(
		std::clamp(cfg->value(ConfigSection, "monitormode", "0").toInt(), 0, 2));

	const float monVol = std::clamp(cfg->value(ConfigSection, "monitorvolume", "0.7").toFloat(), 0.0f, 1.5f);
	m_monitorVolume.store(monVol, std::memory_order_relaxed);
	if (m_monitorGainAtom) { m_monitorGainAtom->store(monVol, std::memory_order_relaxed); }

	m_inputGainDb = std::clamp(cfg->value(ConfigSection, "inputgaindb", "0").toFloat(), -24.0f, 24.0f);
	m_inputGainLinear.store(dbfsToAmp(m_inputGainDb), std::memory_order_relaxed);

	m_hpfEnabled.store(cfg->value(ConfigSection, "hpfenabled", "1").toInt() != 0, std::memory_order_relaxed);
	m_hpfCutoffHz.store(std::clamp(cfg->value(ConfigSection, "hpfcutoff", "80").toFloat(), 20.0f, 250.0f),
		std::memory_order_relaxed);

	m_gateEnabled.store(cfg->value(ConfigSection, "gateenabled", "0").toInt() != 0, std::memory_order_relaxed);
	m_gateThresholdDb = std::clamp(cfg->value(ConfigSection, "gatethreshold", "-45").toFloat(), -60.0f, -10.0f);
	m_gateThresholdLinear.store(dbfsToAmp(m_gateThresholdDb), std::memory_order_relaxed);

	m_limiterEnabled.store(cfg->value(ConfigSection, "limiterenabled", "1").toInt() != 0, std::memory_order_relaxed);

	m_countInBars = std::clamp(cfg->value(ConfigSection, "countinbars", "1").toInt(), 0, 8);
	m_metronomeDuringRecord = cfg->value(ConfigSection, "metronome", "1").toInt() != 0;
	m_thresholdStartEnabled = cfg->value(ConfigSection, "thresholdstart", "0").toInt() != 0;
	m_thresholdStartDb = std::clamp(cfg->value(ConfigSection, "thresholddb", "-36").toFloat(), -54.0f, -6.0f);
	m_latencyCompensationMs = std::clamp(cfg->value(ConfigSection, "latencycompms", "0").toDouble(), 0.0, 250.0);
	m_autoNormalize = cfg->value(ConfigSection, "autonormalize", "0").toInt() != 0;
	m_autoTrimSilence = cfg->value(ConfigSection, "autotrim", "0").toInt() != 0;
	m_takeNamePrefix = cfg->value(ConfigSection, "takeprefix", "Rec");
	m_recordingsDir = cfg->value(ConfigSection, "recordingsdir");
}

void AudioRecorder::saveSettings() const
{
	auto* cfg = ConfigManager::inst();
	if (!cfg) { return; }

	cfg->setValue(ConfigSection, "device", m_inputDeviceId);
	cfg->setValue(ConfigSection, "channelmode", QString::number(static_cast<int>(m_channelMode)));
	cfg->setValue(ConfigSection, "samplerate", QString::number(static_cast<int>(m_requestedSampleRate)));
	cfg->setValue(ConfigSection, "bitdepth", QString::number(static_cast<int>(m_bitDepth)));
	cfg->setValue(ConfigSection, "recordingmode", QString::number(static_cast<int>(m_recordingMode)));
	cfg->setValue(ConfigSection, "monitormode", QString::number(static_cast<int>(m_monitorMode)));
	cfg->setValue(ConfigSection, "monitorvolume", QString::number(m_monitorVolume.load(std::memory_order_relaxed), 'f', 3));
	cfg->setValue(ConfigSection, "inputgaindb", QString::number(m_inputGainDb, 'f', 2));
	cfg->setValue(ConfigSection, "hpfenabled", QString::number(m_hpfEnabled.load(std::memory_order_relaxed) ? 1 : 0));
	cfg->setValue(ConfigSection, "hpfcutoff", QString::number(m_hpfCutoffHz.load(std::memory_order_relaxed), 'f', 1));
	cfg->setValue(ConfigSection, "gateenabled", QString::number(m_gateEnabled.load(std::memory_order_relaxed) ? 1 : 0));
	cfg->setValue(ConfigSection, "gatethreshold", QString::number(m_gateThresholdDb, 'f', 1));
	cfg->setValue(ConfigSection, "limiterenabled", QString::number(m_limiterEnabled.load(std::memory_order_relaxed) ? 1 : 0));
	cfg->setValue(ConfigSection, "countinbars", QString::number(m_countInBars));
	cfg->setValue(ConfigSection, "metronome", QString::number(m_metronomeDuringRecord ? 1 : 0));
	cfg->setValue(ConfigSection, "thresholdstart", QString::number(m_thresholdStartEnabled ? 1 : 0));
	cfg->setValue(ConfigSection, "thresholddb", QString::number(m_thresholdStartDb, 'f', 1));
	cfg->setValue(ConfigSection, "latencycompms", QString::number(m_latencyCompensationMs, 'f', 2));
	cfg->setValue(ConfigSection, "autonormalize", QString::number(m_autoNormalize ? 1 : 0));
	cfg->setValue(ConfigSection, "autotrim", QString::number(m_autoTrimSilence ? 1 : 0));
	cfg->setValue(ConfigSection, "takeprefix", m_takeNamePrefix);
	cfg->setValue(ConfigSection, "recordingsdir", m_recordingsDir);
}

} // namespace lmms
