/*
 * Mixer.h - effect-mixer for LMMS
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef LMMS_MIXER_H
#define LMMS_MIXER_H

#include "AudioBuffer.h"
#include "EffectChain.h"
#include "PdcDelay.h"
#include "JournallingObject.h"
#include "Model.h"
#include "ThreadableJob.h"

#include <atomic>
#include <limits>
#include <mutex>
#include <optional>
#include <vector>
#include <QColor>

namespace lmms
{


class AudioBusHandle;
class MixerRoute;
using MixerRouteVector = std::vector<MixerRoute*>;

class MixerChannel : public ThreadableJob
{
public:
	MixerChannel(int idx, Model* _parent);
	virtual ~MixerChannel();

	EffectChain m_fxChain;

	// set to true if any effect in the channel is enabled and running
	bool m_stillRunning;

	float m_peakLeft;
	float m_peakRight;
	AudioBuffer m_buffer;
	bool m_muteBeforeSolo;
	BoolModel m_muteModel;
	BoolModel m_soloModel;
	FloatModel m_volumeModel;
	QString m_name;
	QMutex m_lock;
	bool m_queued; // are we queued up for rendering yet?
	bool m_muted; // are we muted? updated per period so we don't have to call m_muteModel.value() twice

	// pointers to other channels that this one sends to
	MixerRouteVector m_sends;

	// pointers to other channels that send to this one
	MixerRouteVector m_receives;

	int index() const { return m_channelIndex; }
	void setIndex(int index) { m_channelIndex = index; }

	bool isMaster() { return m_channelIndex == 0; }

	bool requiresProcessing() const override { return true; }
	void unmuteForSolo();
	void unmuteSenderForSolo();
	void unmuteReceiverForSolo();

	auto color() const -> const std::optional<QColor>& { return m_color; }
	void setColor(const std::optional<QColor>& color) { m_color = color; }

	std::atomic_size_t m_dependenciesMet;
	void incrementDeps();
	void processed();

private:
	void doProcessing() override;
	int m_channelIndex;
	std::optional<QColor> m_color;
};

class MixerRoute : public QObject
{
	Q_OBJECT
public:
	MixerRoute( MixerChannel * from, MixerChannel * to, float amount );
	~MixerRoute() override = default;

	mix_ch_t senderIndex() const
	{
		return m_from->index();
	}

	mix_ch_t receiverIndex() const
	{
		return m_to->index();
	}

	FloatModel * amount()
	{
		return &m_amount;
	}

	MixerChannel * sender() const
	{
		return m_from;
	}

	MixerChannel * receiver() const
	{
		return m_to;
	}

	void updateName();

	//! Delay that lines this send up with the slowest input of the receiver (set by the mixer)
	void setCompensation(f_cnt_t frames) { m_pdc.setDelay(frames); }
	f_cnt_t compensation() const { return m_pdc.delay(); }
	//! The sender's output as it should be mixed into the receiver: @p input itself when no delay is
	//! needed, otherwise a delayed copy
	const SampleFrame* compensated(const SampleFrame* input, f_cnt_t frames);

	private:
		MixerChannel * m_from;
		MixerChannel * m_to;
		FloatModel m_amount;
		PdcDelay m_pdc;
		std::vector<SampleFrame> m_pdcBuffer;
};


class LMMS_EXPORT Mixer : public Model, public JournallingObject
{
	Q_OBJECT
public:
	Mixer();
	~Mixer() override;

	void mixToChannel(const AudioBuffer& buffer, mix_ch_t dest);

	void prepareMasterMix();
	void masterMix( SampleFrame* _buf );

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;

	QString nodeName() const override
	{
		return "mixer";
	}

	MixerChannel * mixerChannel( int _ch )
	{
		return m_mixerChannels[_ch];
	}

	// make the output of channel fromChannel go to the input of channel toChannel
	// it is safe to call even if the send already exists
	MixerRoute * createChannelSend(mix_ch_t fromChannel, mix_ch_t toChannel,
						   float amount = 1.0f);
	MixerRoute * createRoute( MixerChannel * from, MixerChannel * to, float amount );

	// delete the connection made by createChannelSend
	void deleteChannelSend(mix_ch_t fromChannel, mix_ch_t toChannel);
	void deleteChannelSend( MixerRoute * route );

	// determine if adding a send from sendFrom to
	// sendTo would result in an infinite mixer loop.
	bool isInfiniteLoop(mix_ch_t fromChannel, mix_ch_t toChannel);
	bool checkInfiniteLoop( MixerChannel * from, MixerChannel * to );

	// return the FloatModel of fromChannel sending its output to the input of
	// toChannel. NULL if there is no send.
	FloatModel * channelSendModel(mix_ch_t fromChannel, mix_ch_t toChannel);

	// add a new channel to the mixer.
	// returns the index of the channel that was just added
	int createChannel();

	// delete a channel from the mixer.
	void deleteChannel(int index);

	// delete all the mixer channels except master and remove all effects
	void clear();

	// re-arrange channels
	void moveChannelLeft(int index);
	void moveChannelRight(int index);

	// reset a channel's name, fx, sends, etc
	void clearChannel(mix_ch_t channelIndex);

	// rename channels when moving etc. if they still have their original name
	void validateChannelName( int index, int oldIndex );

	// check if the index channel receives audio from any other channel
	// or from any instrument or sample track
	bool isChannelInUse(int index);

	void toggledSolo();
	void activateSolo();
	void deactivateSolo();

	inline mix_ch_t numChannels() const
	{
		return m_mixerChannels.size();
	}

	// Bounce capture. While a tap is set, masterMix() outputs the signal at the tap instead of the
	// processed master output, and the engine skips its master gain:
	// - with handles, the sum of those tracks' outputs before they enter the mixer
	// - without handles, the master channel's input before the master effects and fader
	// Only change the tap while the engine is stopped or inside requestChangeInModel().
	void setBounceTap(std::vector<const AudioBusHandle*> handles);
	void clearBounceTap();
	bool hasBounceTap() const { return m_bounceTap != BounceTap::None; }
	// called by AudioBusHandle for every buffer it sends to the mixer
	void captureBounceTap(const AudioBusHandle* handle, const AudioBuffer& buffer);

	//! How late the master output is because of plugin latencies, in frames (after compensation all
	//! paths arrive equally late). With a bounce tap, the latency of the tapped signal instead.
	f_cnt_t outputLatency() const;

	//! Plugin delay compensation: works out every channel's input latency and sets the delays of the
	//! audio buses and sends so all inputs of a channel arrive in time. Runs at the end of each period;
	//! call it directly (with the engine stopped) to have it in place before the first period.
	void updateLatencyCompensation();

	MixerRouteVector m_mixerRoutes;

	//! Peak envelope (30 ms hold, 100 ms release) of the master's low end (< ~120 Hz), for UI effects. Thread safe.
	float bassLevel() const { return m_bassLevel.load(std::memory_order_relaxed); }

private:
	std::atomic<float> m_bassLevel{0.0f};
	float m_bassLpState[2] = {0.0f, 0.0f};
	float m_bassEnv = 0.0f;
	int m_bassHold = 0;
	f_cnt_t channelOutputLatency(mix_ch_t channel);
	std::vector<f_cnt_t> m_channelInputLatency;
	std::vector<f_cnt_t> m_channelOutputLatency; //!< NotComputed until worked out in this pass
	static constexpr auto NotComputed = std::numeric_limits<f_cnt_t>::max();
	f_cnt_t m_masterLatency = 0;
	f_cnt_t m_tapLatency = 0;

	enum class BounceTap { None, Master, Handles };
	BounceTap m_bounceTap = BounceTap::None;
	std::vector<const AudioBusHandle*> m_bounceTapHandles;
	std::vector<SampleFrame> m_bounceTapBuffer;
	std::mutex m_bounceTapMutex;

	// the mixer channels in the mixer. index 0 is always master.
	std::vector<MixerChannel*> m_mixerChannels;

	// make sure we have at least num channels
	void allocateChannelsTo(int num);

	int m_lastSoloed;

	friend class MixerChannel;
} ;


} // namespace lmms

#endif // LMMS_MIXER_H
