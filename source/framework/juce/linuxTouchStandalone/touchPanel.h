#pragma once

#include "lcd.h"
#include "systemMeters.h"
#include "touchGestures.h"

#include "juce_events/juce_events.h"

#include <functional>

namespace jucePluginEditorLib
{
	class PluginEditorState;
}

namespace juceRmlUi
{
	class ElemButton;
	class ElemCanvas;
	class Menu;
}

namespace Rml
{
	class Element;
	class ElementDocument;
}

namespace linuxTouch
{
	// The connection between the app and a skin made for it. The skin may have these elements, all are optional:
	// buttons with the ids TouchKeys, TouchPanic, TouchAudio, TouchFlicker and TouchQuit, TouchStatus for the state of
	// the audio, TouchMeterBattery, TouchMeterCpu and TouchMeterDsp for meters (each with elements of the classes "fill",
	// a bar, and "value"), and TouchLcd for the display. The display shows the names of the checked buttons in
	// TouchLcdTab0 to 2 (or their own text), and the text of PatchName, TouchLcdKnob0 to 2, FocusedParameterName and
	// FocusedParameterValue.
	class TouchPanel : juce::Timer
	{
	public:
		struct Actions
		{
			std::function<void(bool)> showKeyboard;
			std::function<void()> panic;
			std::function<void(juceRmlUi::Menu&)> addAudioEntries;
			std::function<void(bool)> enableFlicker;
			std::function<void()> quit;
			std::function<bool()> hasSeveralFingers;
		};

		TouchPanel(const jucePluginEditorLib::PluginEditorState& _state, Actions _actions);
		~TouchPanel() override;

		// looks for the elements again if the skin has changed. Returns true if the skin has the buttons of the app
		bool connect();

		void setKeyboardVisible(bool _visible);
		void setStatus(const std::string& _status);
		void setMeters(const SystemMeters::State& _state);

	private:
		void timerCallback() override;

		void connect(Rml::ElementDocument& _document);
		void openAudioMenu() const;
		static void setMeter(Rml::Element* _meter, int _percent, bool _good, bool _bad);
		Lcd::Content getLcdContent() const;

		const jucePluginEditorLib::PluginEditorState& m_state;
		const Actions m_actions;

		Lcd m_lcd;
		TouchGestures m_gestures;

		// of the skin that is loaded, valid as long as its document has the id
		juce::String m_id;
		juceRmlUi::ElemButton* m_buttonKeys = nullptr;
		juceRmlUi::ElemButton* m_buttonAudio = nullptr;
		juceRmlUi::ElemCanvas* m_canvas = nullptr;
		Rml::Element* m_status = nullptr;
		Rml::Element* m_meterBattery = nullptr;
		Rml::Element* m_meterCpu = nullptr;
		Rml::Element* m_meterDsp = nullptr;
		Rml::Element* m_title = nullptr;
		Rml::Element* m_focusedName = nullptr;
		Rml::Element* m_focusedValue = nullptr;
		std::array<Rml::Element*, 3> m_tabs{};
		std::array<Rml::Element*, 3> m_knobs{};

		bool m_keyboardVisible = false;
	};
}
