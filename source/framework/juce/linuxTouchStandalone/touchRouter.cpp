#include "touchRouter.h"

#include "touchGestures.h"

#include "juceRmlUi/juceRmlComponent.h"
#include "juceRmlUi/rmlElemButton.h"
#include "juceRmlUi/rmlElemKnob.h"
#include "juceRmlUi/rmlInterfaces.h"

#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/Dictionary.h"
#include "RmlUi/Core/Element.h"

#include <algorithm>

namespace linuxTouch
{
	namespace
	{
		constexpr int g_channel = 1;
		constexpr float g_moveThreshold = 12.0f;	// in units of the window

		template<typename T> T* findParent(Rml::Element* _element)
		{
			for(auto* e = _element; e; e = e->GetParentNode())
			{
				if(auto* result = dynamic_cast<T*>(e))
					return result;
			}
			return nullptr;
		}
	}

	TouchRouter::TouchRouter(juce::Component& _window, juce::MidiKeyboardComponent& _keyboard,
							 juce::MidiKeyboardState& _state)
		: m_window(_window), m_keyboard(_keyboard), m_state(_state)
	{
	}

	void TouchRouter::process(const TouchInput::Event& _event)
	{
		const auto* peer = m_window.getPeer();
		if(!peer)
			return;

		const auto pos = _event.pos / static_cast<float>(peer->getPlatformScaleFactor()) /
			m_window.getDesktopScaleFactor();

		const auto it = m_fingers.find(_event.finger);

		if(_event.phase == TouchInput::Phase::Move)
		{
			if(it != m_fingers.end())
				move(it->second, pos);
			return;
		}

		// also before it begins again, the end is lost if the window was replaced in between
		if(it != m_fingers.end())
		{
			// what it releases may ask for the fingers that are left, or run a dialog that processes more events
			auto finger = std::move(it->second);
			m_fingers.erase(it);
			end(finger, pos);
		}

		if(_event.phase == TouchInput::Phase::Begin)
			begin(m_fingers[_event.finger], pos);
	}

	void TouchRouter::begin(Finger& _finger, const juce::Point<float> _pos)
	{
		_finger.start = _pos;

		auto* component = m_window.getComponentAt(_pos);

		if(component == &m_keyboard && !m_keyboard.isCurrentlyBlockedByAnotherModalComponent())
		{
			_finger.target = Target::Note;
			_finger.firstNote = m_keyboard.getRangeStart();
			playNoteAt(_finger, _pos);
			return;
		}

		if(!hasFinger(Target::Mouse))
		{
			_finger.target = Target::Mouse;

			if(auto* peer = m_window.getPeer())
				peer->toFront(true);

			// a press is where the mouse was before
			sendMouse(_pos, false);
			sendMouse(_pos, true);
			return;
		}

		if(!component || component->isCurrentlyBlockedByAnotherModalComponent())
			return;

		if(auto* button = dynamic_cast<juce::Button*>(component))
		{
			_finger.target = Target::WindowButton;
			_finger.button = button;
		}
		else if(auto* page = dynamic_cast<juceRmlUi::RmlComponent*>(component))
		{
			beginOnPage(_finger, *page, _pos);
		}
	}

	void TouchRouter::beginOnPage(Finger& _finger, juceRmlUi::RmlComponent& _page, const juce::Point<float> _pos) const
	{
		auto* context = _page.getContext();
		if(!context)
			return;

		const juceRmlUi::RmlInterfaces::ScopedAccess access(_page);

		auto* element = context->GetElementAtPoint(toPage(_page, _pos));

		if(auto* knob = findParent<juceRmlUi::ElemKnob>(element))
		{
			// one that the mouse holds is active
			if(knob->IsPseudoClassSet("active"))
				return;
			for(const auto& [_, finger] : m_fingers)
			{
				if(finger.element && finger.element.get() == knob)
					return;
			}
			_finger.target = Target::Knob;
			element = knob;
		}
		else if(auto* button = findParent<juceRmlUi::ElemButton>(element))
		{
			_finger.target = Target::Button;
			element = button;
		}
		else
		{
			return;
		}

		_finger.page = &_page;
		_finger.element = element->GetObserverPtr(element->GetCoreInstance());

		element->DispatchEvent(Rml::EventId::Mousedown, getParameters(_page, _pos));
		_page.enqueueUpdate();
	}

	void TouchRouter::move(Finger& _finger, const juce::Point<float> _pos)
	{
		_finger.moved |= _pos.getDistanceFrom(_finger.start) > g_moveThreshold;

		switch(_finger.target)
		{
		case Target::Mouse:
			sendMouse(_pos, true);
			break;
		case Target::Note:
			playNoteAt(_finger, _pos);
			break;
		case Target::Knob:
			if(_finger.element)
			{
				const juceRmlUi::RmlInterfaces::ScopedAccess access(*_finger.page);

				// only for the knob, the page follows the drag of the mouse
				_finger.element->DispatchEvent("drag", getParameters(*_finger.page, _pos), true, false);
				_finger.page->enqueueUpdate();
			}
			break;
		default:
			break;
		}
	}

	void TouchRouter::end(Finger& _finger, const juce::Point<float> _pos)
	{
		switch(_finger.target)
		{
		case Target::Mouse:
			sendMouse(_pos, false);
			break;
		case Target::Note:
			setNote(_finger, -1, 0.0f);
			break;
		case Target::Knob:
		case Target::Button:
			if(_finger.element)
			{
				const juceRmlUi::RmlInterfaces::ScopedAccess access(*_finger.page);
				const auto parameters = getParameters(*_finger.page, _pos);

				// the page takes a release for the end of all changes, it gets the last one only
				const auto last = !hasFinger(Target::Mouse) && !hasFinger(Target::Knob) && !hasFinger(Target::Button);
				_finger.element->DispatchEvent("mouseup", parameters, true, last);

				if(_finger.element && _finger.target == Target::Button && !_finger.moved)
					_finger.element->DispatchEvent(Rml::EventId::Click, parameters);

				if(_finger.element)
					_finger.page->enqueueUpdate();
			}
			break;
		case Target::WindowButton:
			if(_finger.button && !_finger.moved)
				_finger.button->triggerClick();
			break;
		default:
			break;
		}
	}

	bool TouchRouter::hasFinger(const Target _target) const
	{
		return std::any_of(m_fingers.begin(), m_fingers.end(),
						   [&](const auto& _finger) { return _finger.second.target == _target; });
	}

	void TouchRouter::sendMouse(const juce::Point<float> _pos, const bool _down) const
	{
		auto* peer = m_window.getPeer();
		if(!peer)
			return;

		auto& modifiers = juce::ModifierKeys::currentModifiers;
		modifiers = modifiers.withoutMouseButtons();
		if(_down)
			modifiers = modifiers.withFlags(juce::ModifierKeys::leftButtonModifier);

		peer->handleMouseEvent(juce::MouseInputSource::InputSourceType::mouse, _pos * m_window.getDesktopScaleFactor(),
							   modifiers, juce::MouseInputSource::defaultPressure,
							   juce::MouseInputSource::defaultOrientation, juce::Time::currentTimeMillis());
	}

	// ------------------------------------------------------------------------------------------- keyboard

	void TouchRouter::playNoteAt(Finger& _finger, const juce::Point<float> _pos)
	{
		const auto key = m_keyboard.getNoteAndVelocityAtPosition(m_keyboard.getLocalPoint(&m_window, _pos));

		// a note that is held stays the same if another finger changes the octave
		setNote(_finger, key.note < 0 ? -1 : key.note - m_keyboard.getRangeStart() + _finger.firstNote, key.velocity);
	}

	void TouchRouter::setNote(Finger& _finger, const int _note, const float _velocity)
	{
		if(_finger.note == _note)
			return;

		const auto isHeldByOther = [&](const int _n)
		{
			return std::any_of(m_fingers.begin(), m_fingers.end(),
							   [&](const auto& _f) { return &_f.second != &_finger && _f.second.note == _n; });
		};

		const auto previous = _finger.note;
		_finger.note = _note;

		if(previous >= 0 && !isHeldByOther(previous))
			m_state.noteOff(g_channel, previous, 0.0f);
		if(_note >= 0 && !isHeldByOther(_note))
			m_state.noteOn(g_channel, _note, _velocity);
	}

	void TouchRouter::releaseNotes()
	{
		for(auto& [_, finger] : m_fingers)
		{
			if(finger.target != Target::Note)
				continue;
			setNote(finger, -1, 0.0f);
			finger.target = Target::None;
		}
	}

	// ------------------------------------------------------------------------------------------- page

	Rml::Vector2f TouchRouter::toPage(const juceRmlUi::RmlComponent& _page, const juce::Point<float> _pos) const
	{
		const auto pos = _page.getLocalPoint(&m_window, _pos);
		const auto size = _page.getContext()->GetDimensions();

		return {pos.x * static_cast<float>(size.x) / static_cast<float>(std::max(1, _page.getWidth())),
				pos.y * static_cast<float>(size.y) / static_cast<float>(std::max(1, _page.getHeight()))};
	}

	Rml::Dictionary TouchRouter::getParameters(const juceRmlUi::RmlComponent& _page,
											   const juce::Point<float> _pos) const
	{
		const auto pos = toPage(_page, _pos);

		Rml::Dictionary parameters;
		parameters["mouse_x"] = pos.x;
		parameters["mouse_y"] = pos.y;
		parameters["button"] = 0;
		parameters[TouchGestures::g_otherFinger] = 1;
		return parameters;
	}
}
