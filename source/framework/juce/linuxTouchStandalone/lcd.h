#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace juce
{
	class Image;
}

namespace linuxTouch
{
	// The display as a grid of real dots with four levels of grey, like the one of a hardware synth: text has whole
	// dots, and what is too long for its place scrolls. After the display of KernAmp, a project for the same phone.
	class Lcd
	{
	public:
		static constexpr int g_width = 180;
		static constexpr int g_height = 66;

		struct Content
		{
			struct Tab
			{
				std::string text;
				bool filled = false;
				bool operator == (const Tab& _t) const { return text == _t.text && filled == _t.filled; }
			};

			std::array<Tab, 3> tabs;
			std::string title;
			std::array<std::string, 3> knobs;	// names of the knobs below the display
			std::string popupName;				// the control that is being moved, covers the rest while it is set
			std::string popupValue;

			bool operator == (const Content& _c) const
			{
				return tabs == _c.tabs && title == _c.title && knobs == _c.knobs && popupName == _c.popupName &&
					popupValue == _c.popupValue;
			}
		};

		Lcd();

		// returns true if any dot has changed. To be called regularly, as text may be scrolling
		bool render(const Content& _content);

		// fills the image with dots of the largest whole size that fits
		void paint(juce::Image& _image) const;

	private:
		enum class Font { Normal, Bold, Narrow };
		enum class Align { Left, Center };

		void fill(int _x, int _y, int _w, int _h, uint8_t _level);
		void frame(int _x, int _y, int _w, int _h, uint8_t _level);
		void text(const std::string& _text, int _x, int _baseline, int _w, Font _font, int _scale, Align _align,
				  uint8_t _level);

		static int getTextWidth(const std::string& _text, Font _font, int _scale);

		std::vector<uint8_t> m_dots;
	};
}
