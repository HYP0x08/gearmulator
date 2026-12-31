# Replaces the application of JUCE's Standalone with the one for a phone or tablet that runs Linux, see README.md

set(TUS_LINUX_TOUCH_DIR ${CMAKE_CURRENT_LIST_DIR})

file(STRINGS ${CMAKE_SOURCE_DIR}/source/cpu/dsp56300/source/dsp56kEmu/jit.h TUS_DSP_PATCHED REGEX m_codePages)
if(NOT TUS_DSP_PATCHED)
	message(WARNING "dsp56300.patch is not applied, some sounds will cause dropouts. See ${TUS_LINUX_TOUCH_DIR}/README.md")
endif()

function(useLinuxTouchStandalone targetName productName)
	find_package(PkgConfig REQUIRED)
	pkg_check_modules(TUS_LINUX_TOUCH REQUIRED IMPORTED_TARGET alsa libpipewire-0.3 libsystemd x11 xi)

	set(target ${targetName}_Standalone)

	target_sources(${target} PRIVATE
		${TUS_LINUX_TOUCH_DIR}/app.cpp
		${TUS_LINUX_TOUCH_DIR}/audioIo.cpp ${TUS_LINUX_TOUCH_DIR}/audioIo.h
		${TUS_LINUX_TOUCH_DIR}/lcd.cpp ${TUS_LINUX_TOUCH_DIR}/lcd.h ${TUS_LINUX_TOUCH_DIR}/lcdFonts.h
		${TUS_LINUX_TOUCH_DIR}/fullScreen.cpp ${TUS_LINUX_TOUCH_DIR}/fullScreen.h
		${TUS_LINUX_TOUCH_DIR}/midiIn.cpp ${TUS_LINUX_TOUCH_DIR}/midiIn.h
		${TUS_LINUX_TOUCH_DIR}/scheduling.cpp ${TUS_LINUX_TOUCH_DIR}/scheduling.h
		${TUS_LINUX_TOUCH_DIR}/systemMeters.cpp ${TUS_LINUX_TOUCH_DIR}/systemMeters.h
		${TUS_LINUX_TOUCH_DIR}/touchGestures.cpp ${TUS_LINUX_TOUCH_DIR}/touchGestures.h
		${TUS_LINUX_TOUCH_DIR}/touchInput.cpp ${TUS_LINUX_TOUCH_DIR}/touchInput.h
		${TUS_LINUX_TOUCH_DIR}/touchPanel.cpp ${TUS_LINUX_TOUCH_DIR}/touchPanel.h
		${TUS_LINUX_TOUCH_DIR}/touchRouter.cpp ${TUS_LINUX_TOUCH_DIR}/touchRouter.h
	)
	target_compile_definitions(${target} PRIVATE JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
	target_link_libraries(${target} PRIVATE PkgConfig::TUS_LINUX_TOUCH)

	# cmake --install <build> --component <product>-Touch --prefix ~/.local
	set(component ${productName}-Touch)
	install(TARGETS ${target} RUNTIME DESTINATION bin COMPONENT ${component})
	foreach(icon ${CMAKE_CURRENT_SOURCE_DIR}/icon.png ${TUS_LINUX_TOUCH_DIR}/icons/${productName}.png)
		if(EXISTS ${icon})
			install(FILES ${icon} DESTINATION share/icons/hicolor/512x512/apps RENAME ${productName}.png COMPONENT ${component})
			break()
		endif()
	endforeach()
	install(CODE "
		set(PRODUCT \"${productName}\")
		configure_file(\"${TUS_LINUX_TOUCH_DIR}/standalone.desktop.in\" \"\${CMAKE_INSTALL_PREFIX}/share/applications/${productName}.desktop\" @ONLY)"
		COMPONENT ${component})
endfunction()
