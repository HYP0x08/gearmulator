#pragma once

namespace linuxTouch
{
	// JUCE only gives its window the size of the screen, a desktop still shows its bars then. This asks for a full
	// screen as other programs do. For a window that is visible or that is about to be
	void requestFullScreen(unsigned long _window);

	// whether the desktop has granted it, it may also take it back
	bool isFullScreen(unsigned long _window);
}
