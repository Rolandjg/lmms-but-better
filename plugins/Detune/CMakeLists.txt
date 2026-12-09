INCLUDE(BuildPlugin)

BUILD_PLUGIN(detune Detune.cpp DetuneControls.cpp DetuneControlDialog.cpp
	MOCFILES DetuneControls.h DetuneControlDialog.h)
