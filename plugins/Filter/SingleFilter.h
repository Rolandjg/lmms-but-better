/*
 * SingleFilter.h - single multi-mode filter effect plugin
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

#ifndef LMMS_SINGLE_FILTER_H
#define LMMS_SINGLE_FILTER_H

#include <array>
#include <atomic>
#include <cstdint>

#include "Effect.h"
#include "FilterDsp.h"
#include "ModernDsp.h"
#include "SingleFilterControls.h"

namespace lmms
{

class SingleFilterEffect : public Effect
{
public:
	SingleFilterEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key);
	~SingleFilterEffect() override = default;

	ProcessStatus processImpl(SampleFrame* buf, const f_cnt_t frames) override;

	EffectControls* controls() override
	{
		return &m_controls;
	}

protected:
	void onEnabledChanged() override;

private:
	void resetState();
	float sampleLfo(singlefilter::LfoShape shape, double phase);

	SingleFilterControls m_controls;
	std::array<singlefilter::FilterVoice, 2> m_voices;
	dsp::EnvelopeFollower m_follower;
	dsp::Smoother m_cutoffSmoothL;
	dsp::Smoother m_cutoffSmoothR;
	dsp::Smoother m_resSmooth;
	dsp::Smoother m_morphSmooth;

	float m_sampleRate = 0.f;
	int m_lastType = -1;
	bool m_smoothersPrimed = false;
	std::atomic<bool> m_resetPending{false};
	double m_lfoPhase = 0.0;
	int64_t m_shStep = -1;
	float m_shValue = 0.f;

	friend class SingleFilterControls;
};

} // namespace lmms

#endif // LMMS_SINGLE_FILTER_H
