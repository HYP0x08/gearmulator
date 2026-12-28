#include "touchGestures.h"

#include "juceRmlUi/juceRmlComponent.h"
#include "juceRmlUi/rmlElemKnob.h"
#include "juceRmlUi/rmlHelper.h"
#include "juceRmlUi/rmlInterfaces.h"

#include "RmlUi/Core/ComputedValues.h"
#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/Element.h"
#include "RmlUi/Core/Event.h"

#include <cmath>

namespace linuxTouch
{
	namespace
	{
		constexpr float g_moveThreshold = 8;		// dp
		constexpr double g_longPressTime = 600;		// milliseconds
		constexpr float g_slowDownTime = 0.325f;	// seconds
		constexpr float g_minSpeed = 30;			// pixels per second

		constexpr Rml::EventId g_events[] = {Rml::EventId::Mousedown, Rml::EventId::Mousemove, Rml::EventId::Mouseover,
											 Rml::EventId::Mouseup,   Rml::EventId::Click,     Rml::EventId::Dblclick,
											 Rml::EventId::Dragstart, Rml::EventId::Drag,      Rml::EventId::Dragover,
											 Rml::EventId::Dragmove,  Rml::EventId::Dragdrop};

		// the list that a drag from this element scrolls
		Rml::Element* findList(Rml::Element* _element)
		{
			for(auto* e = _element; e; e = e->GetParentNode())
			{
				if (dynamic_cast<juceRmlUi::ElemKnob*>(e) || e->GetTagName() == "scrollbarvertical" ||
					e->GetTagName() == "input")
					return nullptr;

				const auto overflow = e->GetComputedValues().overflow_y();

				if ((overflow == Rml::Style::Overflow::Auto || overflow == Rml::Style::Overflow::Scroll) &&
					e->GetScrollHeight() > e->GetClientHeight() + 1)
					return e;
			}
			return nullptr;
		}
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
		if(!m_componentGuard)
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
			// a finger that rested before it left the list does not throw it
			if(!m_moved || !m_list || juce::Time::getMillisecondCounterHiRes() - m_lastTime > 60)
				m_speed = 0;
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
		m_blockClick = m_list && std::abs(m_speed) > g_minSpeed * 4;
		m_blockHover = false;

		m_pressed = true;
		m_moved = false;
		m_pressPos = juceRmlUi::helper::getMousePos(_event);
		m_pressTime = m_lastTime = juce::Time::getMillisecondCounterHiRes();
		m_lastY = m_pressPos.y;
		m_speed = 0;

		m_list.reset();
		if(auto* list = findList(_event.GetTargetElement()))
		{
			m_list = list->GetObserverPtr(list->GetCoreInstance());
			m_top = m_pressTop = list->GetScrollTop();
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
			m_lastY = pos.y;
			m_lastTime = juce::Time::getMillisecondCounterHiRes();

			if(m_list)
				m_blockClick = true;
		}

		if(!m_list)
			return;

		const auto now = juce::Time::getMillisecondCounterHiRes();
		const auto elapsed = static_cast<float>(now - m_lastTime) * 0.001f;

		if(elapsed > 0.002f)
		{
			m_speed += ((m_lastY - pos.y) / elapsed - m_speed) * 0.4f;
			m_lastY = pos.y;
			m_lastTime = now;
		}

		scrollTo(m_pressTop + m_pressPos.y - pos.y);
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
			if(m_moved || now - m_pressTime < g_longPressTime)
				return;
			onLongPress();
			m_component->enqueueUpdate();
			return;
		}

		if(!m_list || std::abs(m_speed) < g_minSpeed)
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
