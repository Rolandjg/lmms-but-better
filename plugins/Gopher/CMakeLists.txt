include(BuildPlugin)

build_plugin(gopher
	Gopher.cpp
	Gopher.h
	GopherArt.cpp
	GopherArt.h
	GopherStage.cpp
	GopherStage.h
	GopherView.cpp
	GopherView.h
	MOCFILES Gopher.h GopherStage.h GopherView.h
	EMBEDDED_RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/*.png"
)
target_link_libraries(gopher SampleRate::samplerate)
