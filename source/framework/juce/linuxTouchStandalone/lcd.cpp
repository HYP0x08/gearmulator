#include "lcd.h"

#include "lcdFonts.h"

#include "juce_graphics/juce_graphics.h"

#include <chrono>
#include <cmath>

namespace linuxTouch
{
	namespace
	{
		constexpr uint8_t g_off = 0;
		constexpr uint8_t g_faint = 1;
		constexpr uint8_t g_ink = 3;

		constexpr double g_scrollHold = 1.2;	// seconds
		constexpr double g_scrollSpeed = 25.0;	// dots per second

		// A bright, slightly cool backlight. An unlit dot is a shade darker, so the grid shows up close
		constexpr juce::uint8 g_background[3] = {0xd6, 0xe0, 0xe2};
		constexpr juce::uint8 g_levels[4][3] = {
			{0xc9, 0xd4, 0xd6}, {0xa4, 0xac, 0xaf}, {0x86, 0x8d, 0x91}, {0x2a, 0x2f, 0x33}};

		struct FontData
		{
			const lcdFonts::Glyph* glyphs;
			const uint16_t* rows;
		};

		template<typename TFont> FontData getFont(const TFont _font)
		{
			switch(_font)
			{
			case TFont::Bold:		return {lcdFonts::g_boldGlyphs, lcdFonts::g_boldRows};
			case TFont::Narrow:		return {lcdFonts::g_narrowGlyphs, lcdFonts::g_narrowRows};
			case TFont::Normal:
			default:				return {lcdFonts::g_normalGlyphs, lcdFonts::g_normalRows};
			}
		}

		template <typename TCallback>
		void forEachGlyph(const FontData& _font, const std::string& _text, const TCallback& _callback)
		{
			for(size_t i=0; i<_text.size(); ++i)
			{
				int c = static_cast<uint8_t>(_text[i]);

				// UTF-8: there are glyphs for Latin 1 only
				if(c >= 0xc0)
				{
					const auto isLatin = c < 0xc4 && i + 1 < _text.size();
					c = isLatin ? ((c & 0x03) << 6) | (static_cast<uint8_t>(_text[i+1]) & 0x3f) : '?';
					while(i + 1 < _text.size() && (static_cast<uint8_t>(_text[i+1]) & 0xc0) == 0x80)
						++i;
				}

				int index = '?' - ' ';
				if(c >= ' ' && c < ' ' + lcdFonts::g_asciiCount)
					index = c - ' ';
				else if(c >= lcdFonts::g_firstLatin && c < 256)
					index = lcdFonts::g_asciiCount + c - lcdFonts::g_firstLatin;

				_callback(_font.glyphs[index]);
			}
		}
	}

	Lcd::Lcd() : m_dots(static_cast<size_t>(g_width) * g_height, g_off)
	{
	}

	bool Lcd::render(const Content& _content)
	{
		const auto previous = m_dots;
		std::fill(m_dots.begin(), m_dots.end(), g_off);

		if(!_content.popupName.empty())
		{
			frame(1, 1, g_width - 2, g_height - 2, g_ink);
			frame(2, 2, g_width - 4, g_height - 4, g_faint);
			text(_content.popupName, 6, 20, g_width - 12, Font::Bold, 1, Align::Center, g_ink);
			text(_content.popupValue, 6, 50, g_width - 12, Font::Normal, 2, Align::Center, g_ink);
			return m_dots != previous;
		}

		// A thin frame that a dark bracket closes at the bottom, or all dark
		constexpr int tabWidth = (g_width - 8) / 3;
		for(size_t i=0; i<_content.tabs.size(); ++i)
		{
			const auto& tab = _content.tabs[i];
			const auto x = static_cast<int>(i) * (tabWidth + 3) + 1;

			if(tab.filled)
			{
				fill(x, 1, tabWidth, 13, g_ink);
			}
			else
			{
				frame(x, 1, tabWidth, 13, g_faint);
				fill(x, 13, tabWidth, 1, g_ink);
				fill(x, 8, 1, 6, g_ink);
				fill(x + tabWidth - 1, 8, 1, 6, g_ink);
			}
			text(tab.text, x + 2, 11, tabWidth - 4, Font::Narrow, 1, Align::Center, tab.filled ? g_off : g_ink);
		}

		frame(1, 17, g_width - 2, 30, g_faint);
		fill(1, 45, g_width - 2, 2, g_ink);
		text(_content.title, 4, 39, g_width - 8, Font::Normal, 2, Align::Center, g_ink);

		for(size_t i=0; i<_content.knobs.size(); ++i)
		{
			const auto& name = _content.knobs[i];
			constexpr int width = g_width / 3;
			const auto font = getTextWidth(name, Font::Bold, 1) <= width - 4 ? Font::Bold : Font::Narrow;
			text(name, static_cast<int>(i) * width + 2, 60, width - 4, font, 1, Align::Center, g_ink);
		}

		return m_dots != previous;
	}

	void Lcd::paint(juce::Image& _image) const
	{
		const auto size = std::max(1, std::min(_image.getWidth() / g_width, _image.getHeight() / g_height));
		const auto left = (_image.getWidth() - size * g_width) / 2;
		const auto top = (_image.getHeight() - size * g_height) / 2;

		// The gaps between the dots have most of the colour of their dot: the crystal between the electrodes switches
		// partly too, so dark areas stay dark
		juce::PixelARGB dots[4], gaps[4];
		for(int i=0; i<4; ++i)
		{
			const auto& c = g_levels[i];
			dots[i] = juce::PixelARGB(255, c[0], c[1], c[2]);
			const auto mix = [&](const int _j) { return static_cast<juce::uint8>((c[_j] * 3 + g_background[_j]) / 4); };
			gaps[i] = juce::PixelARGB(255, mix(0), mix(1), mix(2));
		}

		const juce::Image::BitmapData data(_image, juce::Image::BitmapData::writeOnly);

		for(int y=0; y<_image.getHeight(); ++y)
		{
			auto* line = reinterpret_cast<juce::PixelARGB*>(data.getLinePointer(y));
			const auto row = std::clamp((y - top) / size, 0, g_height - 1);
			const auto rowIsGap = size > 1 && (y - top) % size == size - 1;

			for(int x=0; x<_image.getWidth(); ++x)
			{
				const auto column = std::clamp((x - left) / size, 0, g_width - 1);
				const auto isGap = rowIsGap || (size > 1 && (x - left) % size == size - 1);
				const auto level = m_dots[static_cast<size_t>(row) * g_width + static_cast<size_t>(column)];
				line[x] = isGap ? gaps[level] : dots[level];
			}
		}
	}

	void Lcd::fill(const int _x, const int _y, const int _w, const int _h, const uint8_t _level)
	{
		for(int y=std::max(0, _y); y<std::min(g_height, _y + _h); ++y)
		{
			for(int x=std::max(0, _x); x<std::min(g_width, _x + _w); ++x)
				m_dots[static_cast<size_t>(y) * g_width + static_cast<size_t>(x)] = _level;
		}
	}

	void Lcd::frame(const int _x, const int _y, const int _w, const int _h, const uint8_t _level)
	{
		fill(_x, _y, _w, 1, _level);
		fill(_x, _y + _h - 1, _w, 1, _level);
		fill(_x, _y, 1, _h, _level);
		fill(_x + _w - 1, _y, 1, _h, _level);
	}

	int Lcd::getTextWidth(const std::string& _text, const Font _font, const int _scale)
	{
		int width = 0;
		forEachGlyph(getFont(_font), _text, [&](const lcdFonts::Glyph& _glyph) { width += _glyph.advance; });
		return width * _scale;
	}

	void Lcd::text(const std::string& _text, const int _x, const int _baseline, const int _w, const Font _font,
				   const int _scale, const Align _align, const uint8_t _level)
	{
		const auto font = getFont(_font);
		const auto width = getTextWidth(_text, _font, _scale);

		const auto draw = [&](int _pen)
		{
			forEachGlyph(font, _text, [&](const lcdFonts::Glyph& _glyph)
			{
				for(int row=0; row<_glyph.rowCount; ++row)
				{
					auto bits = static_cast<uint32_t>(font.rows[_glyph.firstRow + row]);
					for(int column=0; bits; ++column, bits >>= 1)
					{
						if(!(bits & 1))
							continue;
						const auto x = _pen + (_glyph.left + column) * _scale;
						if(x >= _x && x + _scale <= _x + _w)
							fill(x, _baseline + (row - _glyph.top) * _scale, _scale, _scale, _level);
					}
				}
				_pen += _glyph.advance * _scale;
			});
		};

		if(width <= _w)
		{
			draw(_align == Align::Center ? _x + (_w - width) / 2 : _x);
			return;
		}

		// An endless loop: it holds at the start, then runs left, and its start follows its end after a gap
		const auto period = width + 24 * _scale;
		const auto cycle = g_scrollHold + period / g_scrollSpeed;
		const auto time = std::fmod(
			std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), cycle);
		const auto offset =
			time < g_scrollHold ? 0 : std::min(period - 1, static_cast<int>((time - g_scrollHold) * g_scrollSpeed));
		draw(_x - offset);
		draw(_x - offset + period);
	}
}
