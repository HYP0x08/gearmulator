#pragma once

#include "juce_gui_basics/juce_gui_basics.h"

#include <functional>

struct _XDisplay;

namespace linuxTouch
{
	// All fingers on a window. JUCE only knows the mouse on Linux, and X11 turns the first finger into one, the others
	// do not arrive. As long as this is connected X11 sends no mouse events for fingers on the window any more.
	class TouchInput
	{
	public:
		enum class Phase
		{
			Begin,
			Move,
			End
		};

		struct Event
		{
			int finger;					// the same from Begin to End
			Phase phase;
			juce::Point<float> pos;		// pixels in the window
		};

		explicit TouchInput(std::function<void(const Event&)> _callback);
		~TouchInput();

		TouchInput(const TouchInput&) = delete;
		TouchInput& operator = (const TouchInput&) = delete;

		// To be called again now and then, a window may be replaced by another one. Returns false if there is no touch
		bool connect(unsigned long _window);

	private:
		void read();

		const std::function<void(const Event&)> m_callback;

		_XDisplay* m_display = nullptr;	// of its own, the one of JUCE drops these events
		int m_opcode = 0;
		unsigned long m_window = 0;
	};
}
