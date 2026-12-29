#include "touchGestures.h"

#include "juceRmlUi/juceRmlComponent.h"
#include "juceRmlUi/rmlElemKnob.h"
#include "juceRmlUi/rmlHelper.h"
#include "juceRmlUi/rmlInterfaces.h"

#include "RmlUi/Core/ComputedValues.h"
#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/Element.h"
#include "RmlUi/Core/Event.h"

#include <algorithm>
#include <cmath>

namespace linuxTouch
{
	namespace
	{
		constexpr float g_moveThreshold = 8;		// dp
		constexpr double g_longPressTime = 600;		// milliseconds
		constexpr float g_slowDownTime = 0.325f;	// seconds
		constexpr float g_minSpeed = 15;			// dp per second, a list stops below it

		// A throw. The speed is the one of the last moments and not of the last move: a finger that is lifted rolls a
		// few pixels within some milliseconds, the list would go on by itself after each touch
		constexpr double g_throwTime = 100;			// milliseconds
		constexpr double g_minThrowTime = 25;
		constexpr float g_minThrowSpeed = 220;		// dp per second
		constexpr float g_maxThrowSpeed = 3500;

		constexpr float g_scrollbarWidth = 28;		// dp, for a finger. It is drawn narrower

		constexpr Rml::EventId g_events[] = {Rml::EventId::Mousedown, Rml::EventId::Mousemove, Rml::EventId::Mouseover,
											 Rml::EventId::Mouseup,   Rml::EventId::Click,     Rml::EventId::Dblclick,
											 Rml::EventId::Dragstart, Rml::EventId::Drag,      Rml::EventId::Dragover,
											 Rml::EventId::Dragmove,  Rml::EventId::Dragdrop};

		// the list that a drag from this element scrolls
		Rml::Element* findList(Rml::Element* _element)
		{
			for(auto* e = _element; e; e = e->GetParentNode())
			{
				if(dynamic_cast<juceRmlUi::ElemKnob*>(e) || e->GetTagName() == "input")
					return nullptr;

				const auto overflow = e->GetComputedValues().overflow_y();

				if ((overflow == Rml::Style::Overflow::Auto || overflow == Rml::Style::Overflow::Scroll) &&
					e->GetScrollHeight() > e->GetClientHeight() + 1)
					return e;
			}
			return nullptr;
		}

		bool isPartOf(const Rml::Element* _element, const Rml::String& _tag)
		{
			for(const auto* e = _element; e; e = e->GetParentNode())
			{
				if(e->GetTagName() == _tag)
					return true;
			}
			return false;
		}

		// the elements of a scroll bar are not part of the document
		Rml::Element* findInnerChild(Rml::Element* _parent, const Rml::String& _tag)
		{
			for(int i = _parent ? _parent->GetNumChildren() : 0; _parent && i < _parent->GetNumChildren(true); ++i)
			{
				if(auto* child = _parent->GetChild(i); child->GetTagName() == _tag)
					return child;
			}
			return nullptr;
		}

		// how far the list moves if its scroll bar is moved by one pixel
		float getScrollbarRatio(Rml::Element& _list)
		{
			auto* track = findInnerChild(&_list, "scrollbarvertical");
			auto* bar = findInnerChild(track, "sliderbar");
			if(!bar)
				return 0;
			const auto way = track->GetBox().GetSize().y - bar->GetBox().GetSize(Rml::BoxArea::Border).y;
			return way < 1 ? 0 : (_list.GetScrollHeight() - _list.GetClientHeight()) / way;
		}
	}

	TouchGestures::TouchGestures(std::function<bool()> _hasSeveralFingers)
		: m_hasSeveralFingers(std::move(_hasSeveralFingers))
	{
	}

	TouchGestures::~TouchGestures()
	{
		disconnect();
	}

	void TouchGestures::connect(juceRmlUi::RmlComponent* _component)
	{
		auto* context = _component ? _component->getContext() : nullptr;
		auto* root = context ? context->GetRootElement() : nullptr;

		if(root == m_root)
			return;

		disconnect();

		if(!root)
			return;

		m_component = _component;
		m_componentGuard = _component;
		m_root = root;

		const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_component);
		for(const auto id : g_events)
			m_root->AddEventListener(id, this, true);
	}

	void TouchGestures::disconnect()
	{
		stopTimer();
		m_list.reset();
		m_pressed = false;

		if(m_root && m_componentGuard)
		{
			const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_component);
			auto* root = m_root;
			for(const auto id : g_events)
				root->RemoveEventListener(id, this, true);
		}

		m_root = nullptr;
		m_component = nullptr;
	}

	void TouchGestures::OnDetach(Rml::Element* _element)
	{
		if(_element != m_root)
			return;

		stopTimer();
		m_list.reset();
		m_pressed = false;
		m_root = nullptr;
	}

	void TouchGestures::ProcessEvent(Rml::Event& _event)
	{
		if(!m_componentGuard || _event.GetParameter<int>(g_otherFinger, 0))
			return;

		switch(_event.GetId())
		{
		case Rml::EventId::Mousedown:
			if(juceRmlUi::helper::getMouseButton(_event) == juceRmlUi::MouseButton::Left)
				onPress(_event);
			break;
		case Rml::EventId::Mousemove:
			if(m_pressed)
				onMove(_event);
			[[fallthrough]];
		case Rml::EventId::Mouseover:
			if(m_blockHover)
				_event.StopImmediatePropagation();
			break;
		case Rml::EventId::Mouseup:
			if(!m_pressed)
				break;
			m_pressed = false;
			m_speed = m_moved && m_list && m_scrollbarRatio == 0 ? getThrowSpeed() : 0;
			m_lastTime = juce::Time::getMillisecondCounterHiRes();
			break;
		case Rml::EventId::Click:
		case Rml::EventId::Dblclick:
			if(m_blockClick)
				_event.StopImmediatePropagation();
			break;
		default:
			// a list is scrolled instead of having its entries dragged
			if(m_list)
				_event.StopImmediatePropagation();
			break;
		}
	}

	void TouchGestures::onPress(const Rml::Event& _event)
	{
		// a touch that stops a list which still moves is no click
		const auto dp = m_component->getContext()->GetDensityIndependentPixelRatio();
		m_blockClick = m_list && std::abs(m_speed) > g_minSpeed * dp * 4;
		m_blockHover = false;

		m_pressed = true;
		m_moved = false;
		m_pressPos = juceRmlUi::helper::getMousePos(_event);
		m_pressTime = juce::Time::getMillisecondCounterHiRes();
		m_speed = 0;
		m_track.clear();

		m_scrollbarRatio = 0;
		m_list.reset();

		auto* target = _event.GetTargetElement();
		const auto isScrollbar = isPartOf(target, "scrollbarvertical");

		// By itself the bar scrolls by a page if it is touched but not hit exactly
		m_blockClick |= isScrollbar;

		// it can be dragged without help, but only there
		if(isScrollbar && isPartOf(target, "sliderbar"))
			return;

		if(auto* list = findList(target))
		{
			m_list = list->GetObserverPtr(list->GetCoreInstance());
			m_top = m_pressTop = list->GetScrollTop();

			// it may be on its way to the selected sound, that would go on below the finger
			list->ScrollTo({list->GetScrollLeft(), m_top}, Rml::ScrollBehavior::Smooth);

			const auto right = list->GetAbsoluteOffset(Rml::BoxArea::Border).x +
				list->GetBox().GetSize(Rml::BoxArea::Border).x;
			if(m_pressPos.x > right - g_scrollbarWidth * dp)
				m_scrollbarRatio = getScrollbarRatio(*list);
		}

		startTimerHz(60);
	}

	void TouchGestures::onMove(const Rml::Event& _event)
	{
		const auto pos = juceRmlUi::helper::getMousePos(_event);
		const auto threshold = g_moveThreshold * m_component->getContext()->GetDensityIndependentPixelRatio();

		if(!m_moved)
		{
			if((pos - m_pressPos).Magnitude() < threshold)
				return;

			m_moved = true;
			m_pressPos = pos;		// the list starts without a jump

			if(m_list)
				m_blockClick = true;
		}

		if(!m_list)
			return;

		const auto now = juce::Time::getMillisecondCounterHiRes();

		m_track.emplace_back(now, pos.y);
		while(now - m_track.front().first > g_throwTime)
			m_track.pop_front();

		if(m_scrollbarRatio > 0)
			scrollTo(m_pressTop + (pos.y - m_pressPos.y) * m_scrollbarRatio);
		else
			scrollTo(m_pressTop + m_pressPos.y - pos.y);
	}

	float TouchGestures::getThrowSpeed() const
	{
		// a finger that rested before it left the list does not throw it
		const auto now = juce::Time::getMillisecondCounterHiRes();
		const auto first = std::find_if(m_track.begin(), m_track.end(),
										[&](const auto& _t) { return now - _t.first <= g_throwTime; });

		if(first == m_track.end() || m_track.back().first - first->first < g_minThrowTime)
			return 0;

		// up to now, a finger that has slowed down is slow
		const auto dp = m_component->getContext()->GetDensityIndependentPixelRatio();
		const auto speed = (first->second - m_track.back().second) / static_cast<float>(now - first->first) * 1000.0f;

		if(std::abs(speed) < g_minThrowSpeed * dp)
			return 0;
		return juce::jlimit(-g_maxThrowSpeed * dp, g_maxThrowSpeed * dp, speed);
	}

	void TouchGestures::scrollTo(const float _top)
	{
		const auto end = m_list->GetScrollHeight() - m_list->GetClientHeight();
		m_top = juce::jlimit(0.0f, std::max(0.0f, end), _top);
		m_list->SetScrollTop(std::round(m_top));
	}

	void TouchGestures::onLongPress()
	{
		auto* context = m_component->getContext();

		m_pressed = false;
		m_blockClick = true;

		context->ProcessMouseButtonUp(0, 0);
		context->ProcessMouseButtonDown(1, 0);
		context->ProcessMouseButtonUp(1, 0);

		m_blockHover = true;
	}

	void TouchGestures::timerCallback()
	{
		if(!m_root || !m_componentGuard)
		{
			stopTimer();
			return;
		}

		const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_component);
		const auto now = juce::Time::getMillisecondCounterHiRes();

		if(m_pressed)
		{
			// a finger that rests on a knob while others play or turn something does not ask for a menu
			if(m_hasSeveralFingers())
				m_pressTime = now;

			if(m_moved || m_blockClick || now - m_pressTime < g_longPressTime)
				return;
			onLongPress();
			m_component->enqueueUpdate();
			return;
		}

		if(!m_list || std::abs(m_speed) < g_minSpeed * m_component->getContext()->GetDensityIndependentPixelRatio())
		{
			m_speed = 0;
			stopTimer();
			return;
		}

		const auto elapsed = std::min(0.1f, static_cast<float>(now - m_lastTime) * 0.001f);
		m_lastTime = now;

		const auto target = m_top + m_speed * elapsed;
		scrollTo(target);
		m_speed = m_top == target ? m_speed * std::exp(-elapsed / g_slowDownTime) : 0; // stops at the end of the list

		m_component->enqueueUpdate();
	}
}
