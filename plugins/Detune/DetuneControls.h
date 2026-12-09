/*
 * DetuneControls.h - controls for the multi-voice unison detune effect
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

#ifndef LMMS_DETUNE_CONTROLS_H
#define LMMS_DETUNE_CONTROLS_H

#include <array>
#include <atomic>

#include "ComboBoxModel.h"
#include "DetuneControlDialog.h"
#include "DetuneDsp.h"
#include "EffectControls.h"
#include "ModernWidgets.h"

namespace lmms
{

class DetuneEffect;

class DetuneControls : public EffectControls
{
	Q_OBJECT
public:
	DetuneControls(DetuneEffect* effect);
	~DetuneControls() override = default;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& parent) override;
	inline QString nodeName() const override { return "DetuneControls"; }
	gui::EffectControlDialog* createView() override { return new gui::DetuneControlDialog(this); }
	int controlCount() override { return 14; }

	void applyPreset(int index);

	// Written by the audio thread for the editor visualizer
	ScopeBuffer m_scope; //!< stereo output scope (L and R)
	std::array<std::atomic<float>, detune::MaxVoices> m_liveCents{};
	std::array<std::atomic<float>, detune::MaxVoices> m_livePan{};
	std::array<std::atomic<float>, detune::MaxVoices> m_liveGain{};
	std::array<std::atomic<float>, detune::MaxVoices> m_liveStack{};
	std::atomic<float> m_liveEnergy{0.f};
	std::atomic<bool> m_telemetryValid{false};
	float m_outPeakL = 0.f;
	float m_outPeakR = 0.f;

private:
	DetuneEffect* m_effect;

	ComboBoxModel m_presetModel;
	ComboBoxModel m_modeModel;

	IntModel m_voicesModel;
	FloatModel m_detuneModel;
	FloatModel m_blendModel;
	FloatModel m_widthModel;

	FloatModel m_scatterModel;
	FloatModel m_driftModel;
	FloatModel m_rateModel;
	FloatModel m_sizeModel;

	FloatModel m_toneModel;
	BoolModel m_keepBassModel;
	FloatModel m_mixModel;
	FloatModel m_gainModel;

	bool m_loadingPreset = false;

	friend class DetuneEffect;
	friend class gui::DetuneControlDialog;
	friend class gui::DetuneDisplay;
};

} // namespace lmms

#endif // LMMS_DETUNE_CONTROLS_H
