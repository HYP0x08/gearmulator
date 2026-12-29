#pragma once

#include "juce_gui_basics/juce_gui_basics.h"

#include "RmlUi/Core/EventListener.h"
#include "RmlUi/Core/ObserverPtr.h"
#include "RmlUi/Core/Types.h"

#include <deque>
#include <functional>

namespace juceRmlUi
{
	class RmlComponent;
}

namespace linuxTouch
{
	// What a finger does that a mouse does not, for all elements of a skin: a drag scrolls the list below it, which
	// goes on for a moment when the finger leaves it, and a long press is a click of the right mouse button.
	class TouchGestures final : Rml::EventListener, juce::Timer
	{
	public:
		// a parameter of events that are not of the finger that is the mouse. It has the gestures
		static constexpr auto g_otherFinger = "other_finger";

		explicit TouchGestures(std::function<bool()> _hasSeveralFingers);
		~TouchGestures() override;

		TouchGestures(const TouchGestures&) = delete;
		TouchGestures& operator = (const TouchGestures&) = delete;

		void connect(juceRmlUi::RmlComponent* _component);

	private:
		void ProcessEvent(Rml::Event& _event) override;
		void OnDetach(Rml::Element* _element) override;

		void timerCallback() override;

		void onPress(const Rml::Event& _event);
		void onMove(const Rml::Event& _event);
		void onLongPress();
		void scrollTo(float _top);
		float getThrowSpeed() const;
		void disconnect();

		const std::function<bool()> m_hasSeveralFingers;

		juce::Component::SafePointer<juce::Component> m_componentGuard;
		juceRmlUi::RmlComponent* m_component = nullptr;
		Rml::Element* m_root = nullptr;

		Rml::ObserverPtr<Rml::Element> m_list;

		bool m_pressed = false;
		bool m_moved = false;			// too far for a click
		bool m_blockClick = false;
		bool m_blockHover = false;		// the finger is still where a menu has opened, that chooses nothing
		Rml::Vector2f m_pressPos;
		double m_pressTime = 0;			// milliseconds
		float m_pressTop = 0;

		float m_top = 0;				// of the list, exact
		float m_scrollbarRatio = 0;		// the finger moves the scroll bar if not 0
		float m_speed = 0;				// of the list after a throw, pixels per second
		double m_lastTime = 0;
		std::deque<std::pair<double, float>> m_track;	// where the finger was lately: time and y
	};
}
