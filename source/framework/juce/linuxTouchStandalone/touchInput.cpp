#include "touchInput.h"

// last, it defines macros with names like Bool and None
#include <X11/extensions/XInput2.h>

namespace linuxTouch
{
	TouchInput::TouchInput(std::function<void(const Event&)> _callback) : m_callback(std::move(_callback))
	{
		m_display = XOpenDisplay(nullptr);
		if(!m_display)
			return;

		int event, error, major = 2, minor = 2;

		if(!XQueryExtension(m_display, "XInputExtension", &m_opcode, &event, &error) ||
		   XIQueryVersion(m_display, &major, &minor) != Success || major * 10 + minor < 22)
		{
			XCloseDisplay(m_display);
			m_display = nullptr;
			return;
		}

		juce::LinuxEventLoop::registerFdCallback(ConnectionNumber(m_display), [this](int) { read(); });
	}

	TouchInput::~TouchInput()
	{
		if(!m_display)
			return;
		juce::LinuxEventLoop::unregisterFdCallback(ConnectionNumber(m_display));
		XCloseDisplay(m_display);
	}

	bool TouchInput::connect(const unsigned long _window)
	{
		if(!m_display || !_window)
			return false;
		if(m_window == _window)
			return true;

		unsigned char bits[XIMaskLen(XI_LASTEVENT)]{};
		XISetMask(bits, XI_TouchBegin);
		XISetMask(bits, XI_TouchUpdate);
		XISetMask(bits, XI_TouchEnd);
		XIEventMask mask{XIAllMasterDevices, sizeof(bits), bits};

		XISelectEvents(m_display, _window, &mask, 1);

		// the window may not exist yet for this connection, that is not reported here
		int count = 0;
		auto* selected = XIGetSelectedEvents(m_display, _window, &count);
		if(selected)
			XFree(selected);
		if(count > 0)
			m_window = _window;

		read();		// what came with the answer does not wake up the event loop
		return m_window == _window;
	}

	void TouchInput::read()
	{
		while(XPending(m_display))
		{
			XEvent event;
			XNextEvent(m_display, &event);

			auto& cookie = event.xcookie;
			if(cookie.type != GenericEvent || cookie.extension != m_opcode || !XGetEventData(m_display, &cookie))
				continue;

			Event e{0, Phase::Move, {}};
			bool valid = true;

			switch(cookie.evtype)
			{
			case XI_TouchBegin:		e.phase = Phase::Begin;	break;
			case XI_TouchUpdate:	e.phase = Phase::Move;	break;
			case XI_TouchEnd:		e.phase = Phase::End;	break;
			default:				valid = false;			break;
			}

			if(valid)
			{
				const auto& d = *static_cast<const XIDeviceEvent*>(cookie.data);
				e.finger = d.detail;
				e.pos = {static_cast<float>(d.event_x), static_cast<float>(d.event_y)};
				valid = d.event == m_window;
			}

			XFreeEventData(m_display, &cookie);

			if(valid)
				m_callback(e);
		}
	}
}
