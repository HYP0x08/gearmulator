#pragma once

#include "touchInput.h"

#include "juce_audio_utils/juce_audio_utils.h"

#include "RmlUi/Core/ObserverPtr.h"
#include "RmlUi/Core/Types.h"

#include <map>

namespace Rml
{
	class Element;
}

namespace juceRmlUi
{
	class RmlComponent;
}

namespace linuxTouch
{
	// Gives every finger something of its own to do. Fingers on the keyboard play notes. The first one elsewhere is the
	// mouse, for all that a window can do with one. While it is down, others turn knobs and press buttons.
	class TouchRouter
	{
	public:
		TouchRouter(juce::Component& _window, juce::MidiKeyboardComponent& _keyboard, juce::MidiKeyboardState& _state);

		void process(const TouchInput::Event& _event);

		bool hasSeveralFingers() const { return m_fingers.size() > 1; }

		// of the fingers that are down. For a keyboard that is about to disappear
		void releaseNotes();

	private:
		enum class Target
		{
			None,
			Mouse,
			Note,
			Knob,
			Button,				// of the skin
			WindowButton		// of juce
		};

		struct Finger
		{
			Target target = Target::None;
			juce::Point<float> start;					// in the window
			bool moved = false;							// too far for a click

			int note = -1;
			int firstNote = 0;							// of the keyboard when the finger went down

			juceRmlUi::RmlComponent* page = nullptr;	// only valid together with the element
			Rml::ObserverPtr<Rml::Element> element;
			juce::Component::SafePointer<juce::Button> button;
		};

		void begin(Finger& _finger, juce::Point<float> _pos);
		void move(Finger& _finger, juce::Point<float> _pos);
		void end(Finger& _finger, juce::Point<float> _pos);

		bool hasFinger(Target _target) const;
		void sendMouse(juce::Point<float> _pos, bool _down) const;
		void setNote(Finger& _finger, int _note, float _velocity);
		void playNoteAt(Finger& _finger, juce::Point<float> _pos);
		void beginOnPage(Finger& _finger, juceRmlUi::RmlComponent& _page, juce::Point<float> _pos) const;
		Rml::Vector2f toPage(const juceRmlUi::RmlComponent& _page, juce::Point<float> _pos) const;
		Rml::Dictionary getParameters(const juceRmlUi::RmlComponent& _page, juce::Point<float> _pos) const;

		juce::Component& m_window;
		juce::MidiKeyboardComponent& m_keyboard;
		juce::MidiKeyboardState& m_state;

		std::map<int, Finger> m_fingers;
	};
}
