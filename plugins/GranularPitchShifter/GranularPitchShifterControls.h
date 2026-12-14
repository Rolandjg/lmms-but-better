/*
 * GranularPitchShifterControls.h
 *
 * Copyright (c) 2024 Lost Robot <r94231/at/gmail/dot/com>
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

#ifndef LMMS_GRANULAR_PITCH_SHIFTER_CONTROLS_H
#define LMMS_GRANULAR_PITCH_SHIFTER_CONTROLS_H

#include <array>
#include <atomic>

#include "ComboBoxModel.h"
#include "EffectControls.h"
#include "GranularPitchShifterControlDialog.h"
#include "ModernWidgets.h"

namespace lmms
{

class GranularPitchShifterEffect;

class GranularPitchShifterControls : public EffectControls
{
	Q_OBJECT
public:
	static constexpr int MaxVisualGrains = 32;

	struct GrainVisual
	{
		std::atomic<float> phase{0.f};
		std::atomic<float> delayNorm{0.f};
		std::atomic<float> pitchSt{0.f};
		std::atomic<float> pan{0.f};
		std::atomic<float> amp{0.f};
		std::atomic<bool> reversed{false};
		std::atomic<bool> active{false};
	};

	GranularPitchShifterControls(GranularPitchShifterEffect* effect);
	~GranularPitchShifterControls() override = default;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& parent) override;
	inline QString nodeName() const override
	{
		return "GranularPitchShifterControls";
	}
	gui::EffectControlDialog* createView() override
	{
		return new gui::GranularPitchShifterControlDialog(this);
	}
	int controlCount() override { return 23; }

	//! Overwrite every parameter (except the ring buffer length) with a factory preset.
	//! Only called for an explicit user pick, never from m_presetModel's dataChanged, so
	//! undo/redo or project loads that restore the preset index don't clobber parameters.
	void applyPreset(int index);

public slots:
	void updateRange();

private:
	GranularPitchShifterEffect* m_effect;
	ComboBoxModel m_presetModel;
	FloatModel m_pitchModel;
	FloatModel m_fineModel;
	FloatModel m_sizeModel;
	FloatModel m_sprayModel;
	FloatModel m_jitterModel;
	FloatModel m_twitchModel;
	FloatModel m_pitchSpreadModel;
	FloatModel m_spraySpreadModel;
	FloatModel m_panSpreadModel;
	FloatModel m_shapeModel;
	FloatModel m_fadeLengthModel;
	FloatModel m_reverseModel;
	FloatModel m_feedbackModel;
	FloatModel m_minLatencyModel;
	FloatModel m_toneModel;
	BoolModel m_prefilterModel;
	BoolModel m_freezeModel;
	FloatModel m_densityModel;
	FloatModel m_glideModel;
	ComboBoxModel m_rangeModel;
	FloatModel m_mixModel;
	FloatModel m_gainModel;

	// Live telemetry written by the audio thread for the editor visualizer & meter
	std::array<GrainVisual, MaxVisualGrains> m_visualGrains{};
	std::atomic<int> m_liveGrainCount{0};
	std::atomic<float> m_liveLatencyMs{10.f};
	std::atomic<float> m_livePitchL{0.f};
	std::atomic<float> m_livePitchR{0.f};
	std::atomic<float> m_liveEnergy{0.f};
	//! Bumped once per processed block, so the editor can tell when telemetry has gone stale
	//! (effect bypassed, asleep, or its effect chain disabled)
	std::atomic<unsigned> m_liveSerial{0};
	ScopeBuffer m_scope;
	float m_outPeakL = 0.f;
	float m_outPeakR = 0.f;

	friend class gui::GranularPitchShifterControlDialog;
	friend class gui::PitchShifterDisplay;
	friend class GranularPitchShifterEffect;
};

} // namespace lmms

#endif // LMMS_GRANULAR_PITCH_SHIFTER_CONTROLS_H
