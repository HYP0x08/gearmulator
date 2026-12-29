#include "touchPanel.h"

#include "jucePluginEditorLib/pluginEditor.h"
#include "jucePluginEditorLib/pluginEditorState.h"

#include "juceRmlUi/juceRmlComponent.h"
#include "juceRmlUi/rmlElemButton.h"
#include "juceRmlUi/rmlElemCanvas.h"
#include "juceRmlUi/rmlElemComboBox.h"
#include "juceRmlUi/rmlElemLight.h"
#include "juceRmlUi/rmlEventListener.h"
#include "juceRmlUi/rmlHelper.h"
#include "juceRmlUi/rmlInterfaces.h"
#include "juceRmlUi/rmlMenu.h"

#include "RmlUi/Core/ElementDocument.h"
#include "RmlUi/Core/StringUtilities.h"

namespace linuxTouch
{
	namespace
	{
		constexpr auto g_idAttribute = "touchPanelId";

		std::string getText(const Rml::Element* _element)
		{
			if(!_element)
				return {};

			// a combo box has its text in an element of its own
			if (const auto* combo = dynamic_cast<const juceRmlUi::ElemComboBox*>(_element);
				combo && combo->GetNumChildren())
				_element = combo->GetChild(0);

			return Rml::StringUtilities::StripWhitespace(
				Rml::StringUtilities::DecodeRml(_element->GetCoreInstance(), _element->GetInnerRML()));
		}

		// the button that is checked, its name if it has one
		const Rml::Element* findChecked(const Rml::Element* _parent)
		{
			for(int i=0; i<_parent->GetNumChildren(); ++i)
			{
				const auto* child = _parent->GetChild(i);
				if (const auto* button = dynamic_cast<const juceRmlUi::ElemButton*>(child);
					button && button->isChecked())
					return button;
				if(const auto* e = findChecked(child))
					return e;
			}
			return nullptr;
		}
	}

	TouchPanel::TouchPanel(const jucePluginEditorLib::PluginEditorState& _state, Actions _actions) :
		m_state(_state), m_actions(std::move(_actions)), m_gestures(m_actions.hasSeveralFingers)
	{
		connect();
		startTimerHz(30);
	}

	TouchPanel::~TouchPanel()
	{
		stopTimer();
	}

	bool TouchPanel::connect()
	{
		const auto* editor = m_state.getEditor();
		auto* document = editor ? editor->getDocument() : nullptr;

		if(!document)
		{
			m_id.clear();
			m_gestures.connect(nullptr);
			m_buttonKeys = nullptr;
			return false;
		}

		if(m_id.isEmpty() || document->GetAttribute<Rml::String>(g_idAttribute, "") != m_id.toStdString())
		{
			const juceRmlUi::RmlInterfaces::ScopedAccess access(*editor->getRmlComponent());
			connect(*document);
			m_gestures.connect(editor->getRmlComponent());
		}
		return m_buttonKeys != nullptr;
	}

	void TouchPanel::connect(Rml::ElementDocument& _document)
	{
		m_id = juce::Uuid().toString();
		_document.SetAttribute(g_idAttribute, m_id.toStdString());

		const auto findButton = [&](const char* _id)
		{ return dynamic_cast<juceRmlUi::ElemButton*>(_document.GetElementById(_id)); };

		const auto addClick = [](juceRmlUi::ElemButton* _button, std::function<void()>&& _action)
		{
			if(_button)
				juceRmlUi::EventListener::AddClick(_button, _action);
		};

		m_buttonKeys = findButton("TouchKeys");
		m_buttonAudio = findButton("TouchAudio");
		auto* buttonFlicker = findButton("TouchFlicker");

		addClick(m_buttonKeys, [this] { m_actions.showKeyboard(m_buttonKeys->isChecked()); });
		addClick(m_buttonAudio, [this] { openAudioMenu(); });
		addClick(buttonFlicker, [this, buttonFlicker] { m_actions.enableFlicker(buttonFlicker->isChecked()); });
		addClick(findButton("TouchPanic"), [this] { m_actions.panic(); });
		addClick(findButton("TouchQuit"), [this] { m_actions.quit(); });

		if(m_buttonKeys)
			m_buttonKeys->setChecked(m_keyboardVisible);
		if(buttonFlicker)
			buttonFlicker->setChecked(juceRmlUi::ElemLight::isFlickerEnabled());

		m_status = _document.GetElementById("TouchStatus");
		m_meterBattery = _document.GetElementById("TouchMeterBattery");
		m_meterCpu = _document.GetElementById("TouchMeterCpu");
		m_meterDsp = _document.GetElementById("TouchMeterDsp");
		m_title = _document.GetElementById("PatchName");
		m_focusedName = _document.GetElementById("FocusedParameterName");
		m_focusedValue = _document.GetElementById("FocusedParameterValue");

		for(size_t i=0; i<m_tabs.size(); ++i)
		{
			m_tabs[i] = _document.GetElementById("TouchLcdTab" + std::to_string(i));
			m_knobs[i] = _document.GetElementById("TouchLcdKnob" + std::to_string(i));
		}

		m_canvas = nullptr;
		if(auto* parent = _document.GetElementById("TouchLcd"))
		{
			m_canvas = juceRmlUi::ElemCanvas::create(parent);
			m_canvas->setRepaintGraphicsCallback([this](juce::Image& _image, juce::Graphics&) { m_lcd.paint(_image); });
		}
	}

	void TouchPanel::setKeyboardVisible(const bool _visible)
	{
		m_keyboardVisible = _visible;

		if(!connect() || m_buttonKeys->isChecked() == _visible)
			return;

		const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_state.getEditor()->getRmlComponent());
		m_buttonKeys->setChecked(_visible);
	}

	void TouchPanel::setStatus(const std::string& _status)
	{
		connect();
		if(m_id.isEmpty() || !m_status)
			return;

		const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_state.getEditor()->getRmlComponent());
		const auto rml = Rml::StringUtilities::EncodeRml(_status);
		if(m_status->GetInnerRML() == rml)
			return;
		m_status->SetInnerRML(rml);
		m_state.getEditor()->getRmlComponent()->enqueueUpdate();
	}

	void TouchPanel::setMeter(Rml::Element* _meter, const int _percent, const bool _good, const bool _bad)
	{
		if(!_meter)
			return;

		_meter->SetClass("good", _good);
		_meter->SetClass("bad", _bad);

		// in the skin these are elements within the meter, so that it decides on their place
		if(auto* fill = _meter->QuerySelector(".fill"))
			fill->SetProperty(Rml::PropertyId::Width, Rml::Property(static_cast<float>(_percent), Rml::Unit::PERCENT));
		if(auto* value = _meter->QuerySelector(".value"))
			value->SetInnerRML(std::to_string(_percent) + '%');
	}

	void TouchPanel::setMeters(const SystemMeters::State& _state)
	{
		connect();
		if(m_id.isEmpty())
			return;

		const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_state.getEditor()->getRmlComponent());

		if(m_meterBattery)
			m_meterBattery->SetClass("none", _state.battery < 0);

		const auto isLow = !_state.charging && _state.battery <= 15;
		setMeter(m_meterBattery, std::max(0, _state.battery), _state.charging, isLow);
		setMeter(m_meterCpu, _state.cpu, false, _state.cpu >= 85);
		setMeter(m_meterDsp, _state.dsp, false, _state.dsp >= 85);

		m_state.getEditor()->getRmlComponent()->enqueueUpdate();
	}

	void TouchPanel::timerCallback()
	{
		connect();

		if(m_id.isEmpty() || !m_canvas)
			return;

		const juceRmlUi::RmlInterfaces::ScopedAccess access(*m_state.getEditor()->getRmlComponent());
		if(m_lcd.render(getLcdContent()))
			m_canvas->repaint();
	}

	Lcd::Content TouchPanel::getLcdContent() const
	{
		Lcd::Content content;

		for(size_t i=0; i<m_tabs.size(); ++i)
		{
			if(!m_tabs[i])
				continue;
			const auto* checked = findChecked(m_tabs[i]);
			const auto* element = checked ? checked : m_tabs[i];
			content.tabs[i].text = element->GetAttribute<Rml::String>("name", "");
			content.tabs[i].filled = m_tabs[i]->HasAttribute("filled");
		}

		content.title = getText(m_title);

		for(size_t i=0; i<m_knobs.size(); ++i)
			content.knobs[i] = getText(m_knobs[i]);

		if(m_focusedName && m_focusedValue && m_focusedName->IsVisible(true))
		{
			content.popupName = getText(m_focusedName);
			content.popupValue = getText(m_focusedValue);
		}
		return content;
	}

	void TouchPanel::openAudioMenu() const
	{
		juceRmlUi::Menu menu;
		m_actions.addAudioEntries(menu);
		const auto pos = m_buttonAudio->GetAbsoluteOffset(Rml::BoxArea::Border);
		menu.runModal(m_buttonAudio, pos, juceRmlUi::Menu::UnknownItemsPerColumn - 1);
	}
}
