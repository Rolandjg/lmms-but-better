/*
 * Detune.h - multi-voice unison detune effect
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

#ifndef LMMS_DETUNE_H
#define LMMS_DETUNE_H

#include "DetuneControls.h"
#include "DetuneDsp.h"
#include "Effect.h"

namespace lmms
{

class DetuneEffect : public Effect
{
public:
	DetuneEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key);
	~DetuneEffect() override = default;

	ProcessStatus processImpl(SampleFrame* buf, const f_cnt_t frames) override;

	EffectControls* controls() override { return &m_controls; }

private:
	DetuneControls m_controls;
	detune::DetuneEngine m_engine;
	float m_sampleRate = 0.f;
};

} // namespace lmms

#endif // LMMS_DETUNE_H
