INCLUDE(BuildPlugin)
include_directories(SYSTEM ${FFTW3F_INCLUDE_DIRS})
LINK_LIBRARIES(${FFTW3F_LIBRARIES})

BUILD_PLUGIN(filter SingleFilter.cpp SingleFilterControls.cpp SingleFilterControlDialog.cpp
	MOCFILES SingleFilterControls.h SingleFilterControlDialog.h)
