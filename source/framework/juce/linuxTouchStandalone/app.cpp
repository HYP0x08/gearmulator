// The standalone for a phone or tablet that runs a normal Linux: one window without decorations that fills the screen,
// always in landscape, a keyboard that can be shown below the panel, and audio and MIDI that follow what is plugged in.
// Replaces JUCE's standalone if gearmulator_LINUX_TOUCH_STANDALONE is set.

#include "audioIo.h"
#include "fullScreen.h"
#include "midiIn.h"
#include "scheduling.h"
#include "systemMeters.h"
#include "touchInput.h"
#include "touchPanel.h"
#include "touchRouter.h"

#include "juce_audio_processors/juce_audio_processors.h"
#include "juce_audio_utils/juce_audio_utils.h"

// defined by the plugin, as for every other wrapper
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter();

#include "juce_audio_plugin_client/detail/juce_CreatePluginFilter.h"

#include "jucePluginEditorLib/pluginEditorState.h"
#include "jucePluginEditorLib/pluginProcessor.h"

#include "juceRmlUi/rmlElemLight.h"
#include "juceRmlUi/rmlMenu.h"

#include "dsp56kBase/logging.h"

#include <csignal>
#include <cstdio>

namespace linuxTouch
{
	namespace
	{
		volatile std::sig_atomic_t g_quitRequested = 0;

		// The plugin, between the audio thread, the MIDI thread and the user interface
		class Synth
		{
		public:
			Synth() : m_processor(juce::createPluginFilterOfType(juce::AudioProcessor::wrapperType_Standalone))
			{
				m_processor->disableNonMainBuses();
				m_midi.reset(44100.0);
			}

			~Synth()
			{
				m_processor->releaseResources();
			}

			juce::AudioProcessor& getProcessor() const { return *m_processor; }

			void prepare(const int _samplerate, const int _blockSize)
			{
				const auto channels =
					std::max(m_processor->getTotalNumInputChannels(), m_processor->getTotalNumOutputChannels());

				const juce::ScopedLock lock(m_processor->getCallbackLock());
				m_processor->setRateAndBufferSizeDetails(_samplerate, _blockSize);
				m_processor->prepareToPlay(_samplerate, _blockSize);
				m_buffer.setSize(std::max(channels, 2), _blockSize);
				m_midi.reset(_samplerate);
			}

			void process(const float* const* _inputs, float* const* _outputs, const int _frames)
			{
				m_buffer.setSize(m_buffer.getNumChannels(), _frames, false, false, true);
				m_buffer.clear();
				for(int c=0; c<std::min(2, m_processor->getTotalNumInputChannels()); ++c)
					m_buffer.copyFrom(c, 0, _inputs[c], _frames);

				m_events.clear();
				m_midi.removeNextBlockOfMessages(m_events, _frames);

				{
					const juce::ScopedLock lock(m_processor->getCallbackLock());
					if(m_processor->isSuspended())
						m_buffer.clear();
					else
						m_processor->processBlock(m_buffer, m_events);
				}

				for(int c=0; c<2; ++c)
					juce::FloatVectorOperations::copy(
						_outputs[c], m_buffer.getReadPointer(std::min(c, m_buffer.getNumChannels() - 1)), _frames);
			}

			void addMidi(juce::MidiMessage _message)
			{
				// the collector wants the time of its own clock
				_message.setTimeStamp(juce::Time::getMillisecondCounterHiRes() * 0.001);
				m_midi.addMessageToQueue(_message);
			}

		private:
			std::unique_ptr<juce::AudioProcessor> m_processor;
			juce::MidiMessageCollector m_midi;
			juce::AudioBuffer<float> m_buffer;		// audio thread
			juce::MidiBuffer m_events;				// audio thread
		};

		constexpr juce::uint32 g_colourBackground = 0xff3e4041;
		constexpr juce::uint32 g_colourSides = 0xff0c0d0e;	// the camera is not noticed there
		constexpr juce::uint32 g_colourButton = 0xff1f2022;
		constexpr juce::uint32 g_colourAccent = 0xffd42a1c;
		constexpr juce::uint32 g_colourText = 0xffe6e9e8;

		// The short side of the window has that many units, whatever its resolution is: a finger needs about 40 of
		// them. A skin for touch devices has a free window size and is shown at that scale
		constexpr float g_unitsOfShortSide = 412.0f;

		// What the desktop draws on top of a window that is not full screen, in units: the status bar and the line on
		// which an app is swiped away. They stay where they are when the panel is turned
		constexpr float g_statusBar = 34.0f;
		constexpr float g_gestureLine = 16.0f;

		// Kept free on a full screen at both short sides, for the camera in the screen and its round corners
		constexpr float g_cameraSide = 34.0f;
		constexpr float g_otherSide = 12.0f;

		// an included skin with this name is for this app
		constexpr auto g_skinName = "TouchTI";
		constexpr auto g_skinFile = "TouchTI.rml";

		class LookAndFeel final : public juce::LookAndFeel_V4
		{
		public:
			void setUnit(const float _unit) { m_unit = _unit; }

			void drawButtonBackground(juce::Graphics& _g, juce::Button& _button, const juce::Colour&, bool,
									  const bool _down) override
			{
				const auto area = _button.getLocalBounds().toFloat().reduced(0.5f);
				const auto lit = _down || _button.getToggleState();
				_g.setGradientFill(juce::ColourGradient::vertical(juce::Colour(lit ? g_colourAccent : 0xff34373a),
																  juce::Colour(lit ? 0xff9c1d12 : 0xff1c1e20), area));
				_g.fillRoundedRectangle(area, 4.0f * m_unit);
				_g.setColour(juce::Colour(0xff0c0d0e));
				_g.drawRoundedRectangle(area, 4.0f * m_unit, juce::jmax(1.0f, 0.6f * m_unit));
			}

			juce::Font getTextButtonFont(juce::TextButton&, int) override { return juce::Font(13.5f * m_unit); }
			juce::Font getPopupMenuFont() override { return juce::Font(15.0f * m_unit); }

		private:
			float m_unit = 1.0f;
		};

		// An entry of the audio menu, a heading has no action
		struct AudioEntry
		{
			juce::String text;
			bool checked = false;
			std::function<void()> action;
		};

		// Everything is in one component that always lies on its long side. While the window is upright it is turned a
		// quarter clockwise in it, so its upper edge is on the right of the phone.
		class Window : public juce::Component, juce::MidiKeyboardState::Listener, juce::ComponentListener, juce::Timer
		{
		public:
			Window(Synth& _synth, AudioIo& _audio, const MidiIn& _midi, juce::PropertiesFile& _settings)
				: Component(_synth.getProcessor().getName())
				, m_synth(_synth), m_audio(_audio), m_midi(_midi), m_settings(_settings)
				, m_keyboard(m_keyboardState, juce::MidiKeyboardComponent::horizontalKeyboard)
			{
				setOpaque(true);
				addAndMakeVisible(m_content);

				m_lookAndFeel.setColour(juce::PopupMenu::backgroundColourId, juce::Colour(g_colourButton));
				m_lookAndFeel.setColour(juce::PopupMenu::highlightedBackgroundColourId, juce::Colour(g_colourAccent));
				setLookAndFeel(&m_lookAndFeel);

				// The keyboard's own buttons, and a bar for a skin that does not have the buttons of the app
				addButton(m_buttonOctaveUp, "Oct +", [this] { setOctave(m_octave + 1); });
				addButton(m_buttonOctaveDown, "Oct -", [this] { setOctave(m_octave - 1); });
				addButton(m_buttonKeys, "Keys", [this] { showKeyboard(!m_keyboard.isVisible()); });
				addButton(m_buttonPanic, "Panic", [this] { panic(); });
				addButton(m_buttonAudio, "Audio", [this] { showAudioMenu(); });
				addButton(m_buttonQuit, "Quit",
						  [] { juce::JUCEApplicationBase::getInstance()->systemRequestedQuit(); });

				m_info.setJustificationType(juce::Justification::centred);
				m_info.setBorderSize({});
				m_info.setMinimumHorizontalScale(0.7f);
				m_info.setColour(juce::Label::textColourId, juce::Colour(g_colourText));
				m_content.addChildComponent(m_info);

				m_keyboard.setWantsKeyboardFocus(false);
				m_keyboard.setScrollButtonsVisible(false);
				m_keyboard.setColour(juce::MidiKeyboardComponent::whiteNoteColourId, juce::Colour(0xffe9eae6));
				m_keyboard.setColour(juce::MidiKeyboardComponent::blackNoteColourId, juce::Colour(0xff17181a));
				m_keyboard.setColour(juce::MidiKeyboardComponent::keySeparatorLineColourId, juce::Colour(0xff6a6d69));
				m_keyboard.setColour(juce::MidiKeyboardComponent::mouseOverKeyOverlayColourId,
									 juce::Colours::transparentBlack);
				m_keyboard.setColour(juce::MidiKeyboardComponent::keyDownOverlayColourId, juce::Colour(g_colourAccent));
				m_keyboard.setColour(juce::MidiKeyboardComponent::shadowColourId, juce::Colours::transparentBlack);
				m_content.addChildComponent(m_keyboard);
				m_keyboardState.addListener(this);

				juceRmlUi::ElemLight::setFlickerEnabled(m_settings.getBoolValue("flicker", true));

				prepareConfig();
				m_editor.reset(m_synth.getProcessor().createEditorIfNeeded());

				if(m_editor)
				{
					m_content.addAndMakeVisible(*m_editor);
					m_editor->addComponentListener(this);

					if(auto* state = getEditorState())
					{
						// the size of the screen decides on the scale. One that the user picks would show a part of the
						// page only, the config gets the right one back
						m_setEditorScale = state->evSetGuiScale;
						state->evSetGuiScale = [safe = juce::Component::SafePointer(this)](int)
						{
							juce::MessageManager::callAsync([safe]
							{
								if(!safe)
									return;
								safe->m_unit = 0.0f;
								safe->layout();
							});
						};

						m_panel = std::make_unique<TouchPanel>(*state, TouchPanel::Actions
						{
							[this](const bool _show) { showKeyboard(_show); },
							[this] { panic(); },
							[this](juceRmlUi::Menu& _menu)
							{
								for(const auto& e : getAudioEntries())
									_menu.addEntry(e.text.toStdString(), static_cast<bool>(e.action), e.checked,
												   e.action, e.action ? "" : "heading");
							},
							[this](const bool _enabled)
							{
								juceRmlUi::ElemLight::setFlickerEnabled(_enabled);
								m_settings.setValue("flicker", _enabled);
							},
							[] { juce::JUCEApplicationBase::getInstance()->systemRequestedQuit(); },
							[this] { return m_touches.hasSeveralFingers(); }
						});
					}
				}

				m_octave = juce::jlimit(1, 7, m_settings.getIntValue("octave", 3));
				addToDesktop(juce::ComponentPeer::windowAppearsOnTaskbar);
				setBounds(juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->totalArea);
				requestFullScreen(getNativeWindow());
				setVisible(true);
				requestFullScreen(getNativeWindow());
				toFront(true);
				connectTouch();

				startTimer(500);
			}

			~Window() override
			{
				m_panel.reset();
				if(m_editor)
				{
					m_editor->removeComponentListener(this);
					m_synth.getProcessor().editorBeingDeleted(m_editor.get());
				}
				m_setEditorScale = nullptr;
				m_editor.reset();
				m_keyboardState.removeListener(this);
				setLookAndFeel(nullptr);
			}

			void paint(juce::Graphics& _g) override
			{
				_g.fillAll(juce::Colour(m_fullScreen ? g_colourSides : g_colourBackground));
			}

			void resized() override
			{
				layout();
			}

			void moved() override
			{
				layout();
			}

			void userTriedToCloseWindow() override
			{
				juce::JUCEApplicationBase::getInstance()->systemRequestedQuit();
			}

		private:
			void addButton(juce::TextButton& _button, const char* _text, std::function<void()>&& _onClick)
			{
				_button.setButtonText(_text);
				_button.setColour(juce::TextButton::textColourOffId, juce::Colour(g_colourText));
				_button.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
				_button.setWantsKeyboardFocus(false);
				_button.onClick = std::move(_onClick);
				m_content.addChildComponent(_button);
			}

			jucePluginEditorLib::PluginEditorState* getEditorState() const
			{
				const auto* processor = dynamic_cast<const jucePluginEditorLib::Processor*>(&m_synth.getProcessor());
				return processor ? processor->getEditorState() : nullptr;
			}

			// The first start picks the skin for touch, the config may name one of a plugin. After that the user
			// decides. Before there is an editor: one that is replaced has shown the legal notice already, it would
			// come up twice
			void prepareConfig() const
			{
				auto* processor = dynamic_cast<jucePluginEditorLib::Processor*>(&m_synth.getProcessor());
				if(!processor)
					return;

				auto& config = processor->getConfig();

				// the file browser starts in the folder of the program otherwise
				for(const auto* path : {"load_path", "save_path"})
				{
					if(config.getValue(path).isEmpty())
						config.setValue(
							path, juce::File::getSpecialLocation(juce::File::userHomeDirectory).getFullPathName());
				}

				if(m_settings.getBoolValue("skinSelected") || !processor->findResource(g_skinFile))
					return;

				m_settings.setValue("skinSelected", true);
				config.setValue("skinDisplayName", g_skinName);
				config.setValue("skinFile", g_skinFile);
				config.setValue("skinFolder", "");
			}

			void layout()
			{
				if(m_inLayout || !m_editor || getWidth() <= 0 || getHeight() <= 0)
					return;
				const juce::ScopedValueSetter<bool> scope(m_inLayout, true);

				const auto turned = getHeight() > getWidth();
				const auto unit = static_cast<float>(std::min(getWidth(), getHeight())) / g_unitsOfShortSide;
				const auto px = [unit](const float _units) { return juce::roundToInt(_units * unit); };

				// first of all: what draws the editor asks for its place in the window when the bounds of the editor
				// change
				m_content.setTransform(
					turned ? juce::AffineTransform(0.0f, -1.0f, static_cast<float>(getWidth()), 1.0f, 0.0f, 0.0f)
						   : juce::AffineTransform());
				m_content.setBounds(0, 0, std::max(getWidth(), getHeight()), std::min(getWidth(), getHeight()));

				m_lookAndFeel.setUnit(unit);

				// the desktop may place the window below the status bar, or draw the bar on top of the window
				const auto statusBar = std::max(0, px(g_statusBar) - std::max(0, getScreenY()));

				auto area = m_content.getLocalBounds();
				if(m_fullScreen)
				{
					// the camera is at the top of an upright screen. If the desktop turns the screen it may be on
					// either side
					area.removeFromLeft(px(g_cameraSide));
					area.removeFromRight(px(turned ? g_otherSide : g_cameraSide));
				}
				else if(turned)
				{
					area.removeFromLeft(statusBar);
					area.removeFromRight(px(g_gestureLine));
				}
				else
				{
					area.removeFromTop(statusBar);
				}

				const auto hasPanel = m_panel && m_panel->connect();

				if(!m_fullScreen && !turned && (m_keyboard.isVisible() || !hasPanel))
					area.removeFromBottom(px(g_gestureLine));	// else the lower edge of the panel is there

				for(auto* button : {&m_buttonKeys, &m_buttonPanic, &m_buttonAudio, &m_buttonQuit})
					button->setVisible(!hasPanel);
				m_info.setVisible(!hasPanel);

				if(!hasPanel)
				{
					auto bar = area.removeFromRight(px(70.0f));
					const auto height = bar.getHeight() / 5;
					for(auto* button : {&m_buttonKeys, &m_buttonPanic, &m_buttonAudio, &m_buttonQuit})
						button->setBounds(bar.removeFromTop(height).reduced(px(3.0f)));
					m_info.setBounds(bar);
					m_info.setFont(juce::Font(9.5f * unit));
					m_buttonKeys.setToggleState(m_keyboard.isVisible(), juce::dontSendNotification);
				}

				for(auto* button : {&m_buttonOctaveUp, &m_buttonOctaveDown})
					button->setVisible(m_keyboard.isVisible());

				if(m_keyboard.isVisible())
				{
					auto keys = area.removeFromBottom(px(136.0f)).withTrimmedTop(px(3.0f));
					auto side = keys.removeFromLeft(px(56.0f));
					m_buttonOctaveUp.setBounds(side.removeFromTop(side.getHeight() / 2).reduced(px(3.0f)));
					m_buttonOctaveDown.setBounds(side.reduced(px(3.0f)));
					m_keyboard.setBounds(keys);
					setOctave(m_octave);
				}

				layoutEditor(area, unit);

				if(m_panel)
					m_panel->setKeyboardVisible(m_keyboard.isVisible());
			}

			void layoutEditor(const juce::Rectangle<int>& _area, const float _unit)
			{
				if(m_editor->isResizable() && !m_editor->getConstrainer()->getFixedAspectRatio())
				{
					// the skin takes any size, it only needs to know how large its units are
					if(m_unit != _unit)
					{
						m_unit = _unit;
						if(m_setEditorScale)
							m_setEditorScale(juce::roundToInt(_unit * 100.0f));
					}
					m_editor->setBounds(_area);
					return;
				}

				if(m_editorAspect <= 0.0f)
					m_editorAspect = static_cast<float>(m_editor->getWidth()) /
						static_cast<float>(std::max(1, m_editor->getHeight()));

				const auto width = std::min(_area.getWidth(),
											juce::roundToInt(static_cast<float>(_area.getHeight()) * m_editorAspect));
				const auto height = juce::roundToInt(static_cast<float>(width) / m_editorAspect);
				m_editor->setBounds(_area.withSizeKeepingCentre(width, height));
			}

			// the editor picks its own size when a skin is loaded, or when the user picks a scale
			void componentMovedOrResized(Component&, bool, const bool _resized) override
			{
				if(!_resized || m_inLayout)
					return;
				juce::MessageManager::callAsync([safe = juce::Component::SafePointer(this)]
				{
					if(!safe)
						return;
					safe->m_editorAspect = 0.0f;
					safe->m_unit = 0.0f;
					safe->layout();
				});
			}

			void showKeyboard(const bool _show)
			{
				if(!_show)
				{
					m_touches.releaseNotes();
					m_keyboardState.allNotesOff(0);
				}
				m_keyboard.setVisible(_show);
				layout();
			}

			void setOctave(const int _octave)
			{
				m_octave = juce::jlimit(1, 7, _octave);
				m_settings.setValue("octave", m_octave);

				constexpr int octaves = 2;
				const auto first = m_octave * 12;
				const auto last = std::min(127, first + octaves * 12);
				m_keyboard.setAvailableRange(first, last);

				int whiteKeys = 0;
				for(int i=first; i<=last; ++i)
					whiteKeys += juce::MidiMessage::isMidiNoteBlack(i) ? 0 : 1;
				m_keyboard.setKeyWidth(static_cast<float>(m_keyboard.getWidth()) /
									   static_cast<float>(std::max(1, whiteKeys)));
			}

			unsigned long getNativeWindow() const
			{
				const auto* peer = getPeer();
				return peer ? static_cast<unsigned long>(
								  reinterpret_cast<juce::pointer_sized_uint>(peer->getNativeHandle())) : 0;
			}

			void connectTouch()
			{
				m_touchInput.connect(getNativeWindow());
			}

			void panic()
			{
				m_keyboardState.allNotesOff(0);
				for(int channel=1; channel<=16; ++channel)
				{
					m_synth.addMidi(juce::MidiMessage::controllerEvent(channel, 64, 0));
					m_synth.addMidi(juce::MidiMessage::allNotesOff(channel));
					m_synth.addMidi(juce::MidiMessage::allSoundOff(channel));
				}
			}

			void handleNoteOn(juce::MidiKeyboardState*, const int _channel, const int _note,
							  const float _velocity) override
			{
				m_synth.addMidi(juce::MidiMessage::noteOn(_channel, _note, _velocity));
			}

			void handleNoteOff(juce::MidiKeyboardState*, const int _channel, const int _note,
							   const float _velocity) override
			{
				m_synth.addMidi(juce::MidiMessage::noteOff(_channel, _note, _velocity));
			}

			void setAudio(const std::function<void(AudioIo::Config&)>& _change)
			{
				auto config = m_audio.getConfig();
				_change(config);
				m_settings.setValue("audioDevice", juce::String(config.device));
				m_settings.setValue("audioRate", config.rate);
				m_settings.setValue("audioPeriod", config.period);
				m_settings.setValue("audioPeriods", config.periods);
				m_settings.setValue("audioSpeaker", config.speaker);
				m_settings.saveIfNeeded();
				m_audio.setConfig(config);
			}

			std::vector<AudioEntry> getAudioEntries()
			{
				const auto config = m_audio.getConfig();

				std::vector<AudioEntry> entries;

				entries.push_back({"Output"});
				entries.push_back({"Auto (sound card first)", config.device == "auto",
								   [this] { setAudio([](auto& _c) { _c.device = "auto"; }); }});
				entries.push_back({"Phone", config.device == "pipewire",
								   [this] { setAudio([](auto& _c) { _c.device = "pipewire"; }); }});
				for(const auto& card : AudioIo::getUsbCards())
					entries.push_back({card.name, config.device == card.hw,
									   [this, hw = card.hw] { setAudio([&](auto& _c) { _c.device = hw; }); }});

				entries.push_back({"Sound card: frames x blocks"});
				for(const auto& [period, periods] : {std::pair{32, 4}, {64, 3}, {64, 4}, {64, 5}, {128, 3}, {256, 3}})
				{
					const auto ms = 1000.0 * period * periods / config.rate;
					entries.push_back(
						{juce::String(period) + " x " + juce::String(periods) + ", " + juce::String(ms, 1) + " ms",
						 config.period == period && config.periods == periods, [this, p = period, n = periods]
						 {
							 setAudio(
								 [&](auto& _c)
								 {
									 _c.period = p;
									 _c.periods = n;
								 });
						 }});
				}

				entries.push_back({"Sound card: sample rate"});
				for(const auto rate : {44100, 48000})
					entries.push_back({juce::String(rate) + " Hz", config.rate == rate,
									   [this, rate] { setAudio([&](auto& _c) { _c.rate = rate; }); }});

				entries.push_back({"Phone: frames per block"});
				for(const auto frames : {128, 256, 512})
					entries.push_back({juce::String(frames), config.speaker == frames,
									   [this, frames] { setAudio([&](auto& _c) { _c.speaker = frames; }); }});

				return entries;
			}

			void showAudioMenu()
			{
				juce::PopupMenu menu;
				for(auto& e : getAudioEntries())
				{
					if(e.action)
						menu.addItem(e.text, true, e.checked, std::move(e.action));
					else
						menu.addSectionHeader(e.text);
				}
				menu.showMenuAsync(juce::PopupMenu::Options()
									   .withTargetComponent(m_buttonAudio)
									   .withStandardItemHeight(m_content.getHeight() / 11));
			}

			void timerCallback() override
			{
				if(g_quitRequested)
				{
					stopTimer();
					juce::JUCEApplicationBase::getInstance()->systemRequestedQuit();
					return;
				}

				connectTouch();

				if(const auto fullScreen = isFullScreen(getNativeWindow()); fullScreen != m_fullScreen)
				{
					m_fullScreen = fullScreen;
					layout();
					repaint();
				}

				// a skin that was loaded since may have the buttons, or no longer
				if(const auto hasPanel = m_panel && m_panel->connect(); hasPanel == m_info.isVisible())
					layout();

				// twice a second would be too nervous for a number
				if((m_updateMeters = !m_updateMeters))
				{
					m_meterState = m_meters.read();
					if(m_panel)
						m_panel->setMeters(m_meterState);
				}

				const auto status = m_audio.getStatus();

				juce::StringArray lines;
				if(!status.error.empty())
					lines.add(status.error);
				lines.add(status.usb ? juce::String(status.name)
									 : juce::String(status.name.empty() ? "no output" : "Phone"));
				lines.add(juce::String(status.rate / 1000.0, 1) + " kHz, " + juce::String(status.period) + " x " +
						  juce::String(status.periods));
				lines.add("load " + juce::String(juce::roundToInt(status.load * 100.0f)) + "%");
				lines.add("dropouts " + juce::String(static_cast<juce::int64>(status.dropouts)));
				lines.add("MIDI inputs " + juce::String(m_midi.getPortCount()));

				if(m_panel)
					m_panel->setStatus(lines.joinIntoString("\n").toStdString());

				// the panel has meters for these
				lines.add("CPU " + juce::String(m_meterState.cpu) + "%, DSP " + juce::String(m_meterState.dsp) + "%");
				if(m_meterState.battery >= 0)
					lines.add("battery " + juce::String(m_meterState.battery) + "%");
				m_info.setText(lines.joinIntoString("\n"), juce::dontSendNotification);
			}

			Synth& m_synth;
			AudioIo& m_audio;
			const MidiIn& m_midi;
			juce::PropertiesFile& m_settings;

			LookAndFeel m_lookAndFeel;
			juce::Component m_content;
			juce::TextButton m_buttonKeys, m_buttonOctaveDown, m_buttonOctaveUp, m_buttonPanic, m_buttonAudio,
				m_buttonQuit;
			juce::Label m_info;
			juce::MidiKeyboardState m_keyboardState;
			juce::MidiKeyboardComponent m_keyboard;
			TouchRouter m_touches{*this, m_keyboard, m_keyboardState};
			TouchInput m_touchInput{[this](const TouchInput::Event& _event) { m_touches.process(_event); }};
			std::unique_ptr<juce::AudioProcessorEditor> m_editor;
			std::function<void(int)> m_setEditorScale;	// of the editor, in percent
			std::unique_ptr<TouchPanel> m_panel;
			float m_editorAspect = 0.0f;	// of a skin with a fixed one
			float m_unit = 0.0f;			// of a skin with a free size
			int m_octave = 3;
			bool m_inLayout = false;
			bool m_fullScreen = false;

			SystemMeters m_meters;
			SystemMeters::State m_meterState;
			bool m_updateMeters = false;
		};
	}

	class App final : public juce::JUCEApplication
	{
	public:
		App()
		{
			juce::PropertiesFile::Options options;
			options.applicationName = JucePlugin_Name;
			options.filenameSuffix = ".touch.settings";
			options.folderName = "~/.config";
			m_properties.setStorageParameters(options);
		}

		const juce::String getApplicationName() override { return JucePlugin_Name; }
		const juce::String getApplicationVersion() override { return JucePlugin_VersionString; }
		bool moreThanOneInstanceAllowed() override { return false; }

		void initialise(const juce::String& _commandLine) override
		{
			for(const auto s : {SIGINT, SIGTERM, SIGHUP})
				signal(s, [](int) { g_quitRequested = 1; });

			// The emulator writes to its log on the DSP threads. Some sounds read addresses that have no memory, which
			// is a line for each word: more than a thread can print that has to be in time
			if(!getenv("TUS_LOG"))
				Logging::setLogFunc([](const std::string&) {});

			initCores();
			m_stayAwake = std::make_unique<StayAwake>(JucePlugin_Name);

			auto& settings = *m_properties.getUserSettings();

			m_synth = std::make_unique<Synth>();

			juce::MemoryBlock state;
			if(state.fromBase64Encoding(settings.getValue("filterState")) && state.getSize() > 0)
				m_synth->getProcessor().setStateInformation(state.getData(), static_cast<int>(state.getSize()));

			const AudioIo::Config defaults;
			AudioIo::Config config;
			config.device = settings.getValue("audioDevice", defaults.device).toStdString();
			config.rate = juce::jlimit(22050, 192000, settings.getIntValue("audioRate", defaults.rate));
			config.period = juce::jlimit(16, 1024, settings.getIntValue("audioPeriod", defaults.period));
			config.periods = juce::jlimit(2, 8, settings.getIntValue("audioPeriods", defaults.periods));
			config.speaker = juce::jlimit(32, 1024, settings.getIntValue("audioSpeaker", defaults.speaker));

			m_midi =
				std::make_unique<MidiIn>([this](const juce::MidiMessage& _message) { m_synth->addMidi(_message); });
			m_audio = std::make_unique<AudioIo>(
				config, JucePlugin_Name,
				[this](const int _samplerate, const int _blockSize) { m_synth->prepare(_samplerate, _blockSize); },
				[this](const float* const* _inputs, float* const* _outputs, const int _frames)
				{ m_synth->process(_inputs, _outputs, _frames); });

			if(!_commandLine.contains("--headless"))
			{
				// what juce shows in windows of its own is made for a mouse on a large screen: dialogs, the file
				// browser
				auto& desktop = juce::Desktop::getInstance();
				if(const auto* display = desktop.getDisplays().getPrimaryDisplay())
				{
					const auto area = display->totalArea;
					desktop.setGlobalScaleFactor(std::max(
						1.0f, static_cast<float>(std::min(area.getWidth(), area.getHeight())) / g_unitsOfShortSide));
				}

				m_window = std::make_unique<Window>(*m_synth, *m_audio, *m_midi, settings);
			}

			// for tests: prints the state of the audio once a second
			if(getenv("TUS_AUDIO_STATS"))
				m_statistics.startTimer(1000);
		}

		void shutdown() override
		{
			m_statistics.stopTimer();
			saveState();
			m_window.reset();
			m_midi.reset();
			m_audio.reset();
			m_synth.reset();
			m_stayAwake.reset();
			m_properties.saveIfNeeded();
		}

		void systemRequestedQuit() override { quit(); }
		void anotherInstanceStarted(const juce::String&) override
		{
			if(m_window)
				m_window->toFront(true);
		}

	private:
		void saveState()
		{
			if(!m_synth)
				return;
			juce::MemoryBlock state;
			m_synth->getProcessor().getStateInformation(state);
			m_properties.getUserSettings()->setValue("filterState", state.toBase64Encoding());
		}

		struct Statistics : juce::Timer
		{
			explicit Statistics(App& _app) : m_app(_app) {}
			void timerCallback() override
			{
				if(g_quitRequested)
					m_app.systemRequestedQuit();
				const auto s = m_app.m_audio->getStatus();
				fprintf(stderr, "audio: %s %d Hz %d x %d, longest block %d%%, dropouts %llu, MIDI inputs %d %s\n",
						s.name.c_str(), s.rate, s.period, s.periods, juce::roundToInt(s.load * 100.0f),
						static_cast<unsigned long long>(s.dropouts), m_app.m_midi->getPortCount(), s.error.c_str());
			}
			App& m_app;
		};

		juce::ApplicationProperties m_properties;
		std::unique_ptr<StayAwake> m_stayAwake;
		std::unique_ptr<Synth> m_synth;
		std::unique_ptr<MidiIn> m_midi;
		std::unique_ptr<AudioIo> m_audio;
		std::unique_ptr<Window> m_window;
		Statistics m_statistics{*this};
	};
}

JUCE_CREATE_APPLICATION_DEFINE(linuxTouch::App)
