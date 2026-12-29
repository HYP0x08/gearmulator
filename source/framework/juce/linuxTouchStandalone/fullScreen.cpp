#include "fullScreen.h"

#include <algorithm>
#include <memory>
#include <vector>

#include <X11/Xatom.h>
#include <X11/Xlib.h>

namespace linuxTouch
{
	namespace
	{
		// a connection of its own, for the message thread
		Display* getDisplay()
		{
			static const std::unique_ptr<Display, decltype(&XCloseDisplay)> display(XOpenDisplay(nullptr),
																					 &XCloseDisplay);
			return display.get();
		}

		std::vector<Atom> getStates(Display* _display, const Window _window)
		{
			Atom type;
			int format;
			unsigned long count, remaining;
			unsigned char* data = nullptr;

			if (XGetWindowProperty(_display, _window, XInternAtom(_display, "_NET_WM_STATE", False), 0, 64, False,
								   XA_ATOM, &type, &format, &count, &remaining, &data) != Success || !data)
				return {};

			std::vector<Atom> states;
			if(type == XA_ATOM && format == 32)
				states.assign(reinterpret_cast<Atom*>(data), reinterpret_cast<Atom*>(data) + count);
			XFree(data);
			return states;
		}

		bool contains(const std::vector<Atom>& _states, const Atom _state)
		{
			return std::find(_states.begin(), _states.end(), _state) != _states.end();
		}
	}

	void requestFullScreen(const unsigned long _window)
	{
		auto* d = getDisplay();
		if(!d || !_window)
			return;

		const auto state = XInternAtom(d, "_NET_WM_STATE", False);
		const auto fullScreen = XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False);

		XWindowAttributes attributes;
		if(!XGetWindowAttributes(d, _window, &attributes))
			return;

		// a window tells it with a property when it appears, after that it has to ask the window manager
		if(attributes.map_state == IsUnmapped)
		{
			if(!contains(getStates(d, _window), fullScreen))
				XChangeProperty(d, _window, state, XA_ATOM, 32, PropModeAppend,
								reinterpret_cast<const unsigned char*>(&fullScreen), 1);
		}
		else
		{
			XEvent event{};
			event.xclient.type = ClientMessage;
			event.xclient.window = _window;
			event.xclient.message_type = state;
			event.xclient.format = 32;
			event.xclient.data.l[0] = 1;	// add
			event.xclient.data.l[1] = static_cast<long>(fullScreen);
			event.xclient.data.l[3] = 1;	// from an application
			XSendEvent(d, attributes.root, False, SubstructureRedirectMask | SubstructureNotifyMask, &event);
		}
		XSync(d, False);
	}

	bool isFullScreen(const unsigned long _window)
	{
		auto* d = getDisplay();
		return d && _window && contains(getStates(d, _window), XInternAtom(d, "_NET_WM_STATE_FULLSCREEN", False));
	}
}
