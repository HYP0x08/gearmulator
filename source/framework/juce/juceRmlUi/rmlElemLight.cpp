#include "rmlElemLight.h"

#include "rmlElemButton.h"
#include "rmlElemKnob.h"

#include "RmlUi/Core/ComputedValues.h"
#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/Mesh.h"
#include "RmlUi/Core/MeshUtilities.h"
#include "RmlUi/Core/PropertyIdSet.h"
#include "RmlUi/Core/RenderManager.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>

namespace juceRmlUi
{
	namespace
	{
		constexpr float g_pi = 3.14159265358979f;

		constexpr double g_frameTime = 1.0 / 30.0;

		// The texture has three tiles: the dark LED, the lit one, and the glow around the lit one. An LED has a radius
		// of one unit, the first two show 1.25 units to each side and the glow 3.2
		constexpr int g_tileSize = 96;
		constexpr float g_lensExtent = 1.25f;
		constexpr float g_glowExtent = 3.2f;

		// a knob has that many LEDs, over the 270 degrees it turns
		constexpr int g_knobLedCount = 11;

		std::atomic<bool> g_flicker{true};
		std::atomic<uint32_t> g_nextIndex{0};

		double getTime()
		{
			static const auto start = std::chrono::steady_clock::now();
			return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		}

		struct Color
		{
			float r = 0, g = 0, b = 0;

			static Color mix(const Color& _a, const Color& _b, const float _t)
			{
				return {_a.r + (_b.r - _a.r) * _t, _a.g + (_b.g - _a.g) * _t, _a.b + (_b.b - _a.b) * _t};
			}
		};

		struct Pixel
		{
			Color color;	// premultiplied
			float alpha = 0;

			void blend(const Color& _color, const float _alpha)
			{
				const auto a = std::clamp(_alpha, 0.0f, 1.0f);
				color = {color.r * (1.0f - a) + _color.r * a, color.g * (1.0f - a) + _color.g * a,
						 color.b * (1.0f - a) + _color.b * a};
				alpha = alpha * (1.0f - a) + a;
			}
		};

		// distance on a gradient between two radii, 0..1
		float gradient(const float _distance, const float _inner, const float _outer)
		{
			return std::clamp((_distance - _inner) / (_outer - _inner), 0.0f, 1.0f);
		}

		// A small domed lens: milky grey while it is dark, with a white-hot core in its colour while it is lit
		Pixel getLensPixel(const float _x, const float _y, const float _texel, const bool _on, const Color& _color)
		{
			const auto coverage = [&](const float _signedDistance) { return 0.5f - _signedDistance / _texel; };

			const auto distance = std::hypot(_x, _y);

			Color lens;
			if(_on)
				lens = Color::mix(Color::mix(_color, {1, 1, 1}, 0.6f), _color,
								  gradient(std::hypot(_x + 0.15f, _y + 0.2f), 0.0f, 1.05f));
			else
				lens = Color::mix({0.66f, 0.68f, 0.67f}, {0.30f, 0.31f, 0.31f},
								  gradient(std::hypot(_x + 0.25f, _y + 0.3f), 0.0f, 1.15f));

			Pixel pixel;
			pixel.blend(lens, coverage(distance - 1.0f));
			pixel.blend({}, 0.75f * coverage(std::abs(distance - 1.0f) - 0.1f));
			pixel.blend({1, 1, 1},
						(_on ? 0.6f : 0.45f) *
							coverage((std::hypot((_x + 0.28f) / 0.32f, (_y + 0.36f) / 0.2f) - 1.0f) * 0.2f));
			return pixel;
		}

		Rml::ColourbPremultiplied toVertexColor(const float _brightness, const float _alpha)
		{
			const auto toByte = [](const float _v)
			{ return static_cast<Rml::byte>(std::lround(std::clamp(_v, 0.0f, 1.0f) * 255.0f)); };
			const auto c = toByte(_brightness * _alpha);
			return {c, c, c, toByte(_alpha)};
		}
	}

	ElemLight::ElemLight(Rml::CoreInstance& _coreInstance, const Rml::String& _tag) :
		Element(_coreInstance, _tag), m_index(g_nextIndex++)
	{
	}

	void ElemLight::setFlickerEnabled(const bool _enabled)
	{
		g_flicker = _enabled;
	}

	bool ElemLight::isFlickerEnabled()
	{
		return g_flicker;
	}

	void ElemLight::OnRender()
	{
		Element::OnRender();

		if (GetAttribute<Rml::String>("type", "") == "backlight")
		{
			renderBacklight();
			return;
		}

		if (const auto* knob = dynamic_cast<const ElemKnob*>(GetParentNode()))
		{
			const auto range = knob->getRange();
			if (range > 0.0f)
				renderKnobLeds(std::clamp((knob->getValue() - knob->getMinValue()) / range, 0.0f, 1.0f));
			return;
		}

		renderLed();
	}

	void ElemLight::OnPropertyChange(const Rml::PropertyIdSet& _changedProperties)
	{
		Element::OnPropertyChange(_changedProperties);

		// the texture has the colour
		if (_changedProperties.Contains(Rml::PropertyId::Color))
			m_texture.reset();
	}

	float ElemLight::getPwm(const Pwm _pwm, const uint32_t _index) const
	{
		if (!g_flicker)
			return 1.0f;

		// only lights that are drawn ask for the next frame, so nothing is redrawn for those on a hidden page
		if (auto* context = GetContext())
			context->RequestNextUpdate(g_frameTime);

		const auto time = getTime();

		const auto beat = _pwm == Pwm::Led ? 7.3 : 3.7;
		const auto depth = _pwm == Pwm::Led ? 0.16f : 0.08f;

		const auto wave = 0.5f + 0.5f * static_cast<float>(std::sin(2.0 * g_pi * beat * time + 0.37 * _index));

		auto hash = static_cast<uint32_t>(time / g_frameTime) * 2654435761u ^
			(static_cast<uint32_t>(_pwm) * 194u + _index) * 40503u;
		hash ^= hash >> 13;
		hash *= 0x5bd1e995u;
		hash ^= hash >> 15;
		const auto jitter = static_cast<float>(hash & 1023u) / 1023.0f;

		return 1.0f - depth * (0.65f * wave * wave + 0.35f * jitter);
	}

	void ElemLight::addLed(Rml::Mesh& _mesh, const Rml::Vector2f _center, const float _radius, const bool _on,
						   const float _pwm) const
	{
		const auto addTile = [&](const int _tile, const float _extent, const Rml::ColourbPremultiplied _color)
		{
			const Rml::Vector2f size(_radius * _extent);
			Rml::MeshUtilities::GenerateQuad(_mesh, _center - size, size * 2.0f, _color,
											 Rml::Vector2f(static_cast<float>(_tile) / 3.0f, 0.0f),
											 Rml::Vector2f(static_cast<float>(_tile + 1) / 3.0f, 1.0f));
		};

		const auto opacity = GetComputedValues().opacity();

		if (!_on || opacity < 1.0f)
			addTile(0, g_lensExtent, toVertexColor(1.0f, 1.0f));

		if (_on && opacity > 0.0f)
		{
			addTile(2, g_glowExtent, toVertexColor(1.0f, _pwm * _pwm * opacity));
			addTile(1, g_lensExtent, toVertexColor(0.55f + 0.45f * _pwm, opacity));
		}
	}

	void ElemLight::renderLed()
	{
		auto on = GetAttribute<int>("on", 0) != 0;

		for (const Rml::Element* e = GetParentNode(); e && !on; e = e->GetParentNode())
		{
			if (const auto* button = dynamic_cast<const ElemButton*>(e))
			{
				on = button->isChecked();
				break;
			}
		}

		const auto size = GetBox().GetSize(Rml::BoxArea::Content);

		Rml::Mesh mesh;
		addLed(mesh, size * 0.5f, std::min(size.x, size.y) * 0.5f, on, on ? getPwm(Pwm::Led, m_index) : 1.0f);
		render(std::move(mesh), true);
	}

	void ElemLight::renderKnobLeds(const float _percent)
	{
		const auto size = GetBox().GetSize(Rml::BoxArea::Content);
		const auto unit = std::min(size.x, size.y) * 0.5f;

		const auto last = static_cast<int>(std::lround(_percent * static_cast<float>(g_knobLedCount - 1)));
		const auto fromCenter = GetAttribute<Rml::String>("from", "") == "center";
		constexpr auto center = g_knobLedCount / 2;

		Rml::Mesh mesh;
		for (int i=0; i<g_knobLedCount; ++i)
		{
			const auto on = fromCenter ? (i >= std::min(center, last) && i <= std::max(center, last))
									   : (_percent > 0.001f && i <= last);
			const auto angle =
				(-135.0f + 270.0f * static_cast<float>(i) / static_cast<float>(g_knobLedCount - 1)) * g_pi / 180.0f;

			addLed(mesh, size * 0.5f + Rml::Vector2f(std::sin(angle), -std::cos(angle)) * (unit * 0.89f), unit * 0.075f,
				   on, on ? getPwm(Pwm::Led, m_index * g_knobLedCount + static_cast<uint32_t>(i)) : 1.0f);
		}
		render(std::move(mesh), true);
	}

	void ElemLight::renderBacklight()
	{
		const auto pwm = getPwm(Pwm::Backlight, 0);
		if (pwm >= 1.0f)
			return;

		Rml::Mesh mesh;
		Rml::MeshUtilities::GenerateQuad(mesh, Rml::Vector2f(0.0f), GetBox().GetSize(Rml::BoxArea::Padding),
										 toVertexColor(0.0f, (1.0f - pwm) * 0.9f));
		render(std::move(mesh), false);
	}

	void ElemLight::render(Rml::Mesh&& _mesh, const bool _textured)
	{
		auto* renderManager = GetRenderManager();
		if (!renderManager)
			return;

		if (_textured && !m_texture)
			createTexture();

		m_geometry = renderManager->MakeGeometry(std::move(_mesh));
		m_geometry.Render(GetAbsoluteOffset(Rml::BoxArea::Content),
						  _textured ? static_cast<Rml::Texture>(*m_texture) : Rml::Texture());
	}

	void ElemLight::createTexture()
	{
		const auto c = GetComputedValues().color();
		const Color color{static_cast<float>(c.red) / 255.0f, static_cast<float>(c.green) / 255.0f,
						  static_cast<float>(c.blue) / 255.0f};

		static std::mutex mutex;
		static std::map<std::pair<Rml::RenderManager*, uint32_t>, std::weak_ptr<Rml::CallbackTexture>> textures;

		const std::scoped_lock lock(mutex);

		auto& shared = textures[{GetRenderManager(),
								 static_cast<uint32_t>(c.red) << 16 | static_cast<uint32_t>(c.green) << 8 | c.blue}];
		m_texture = shared.lock();
		if (m_texture)
			return;

		m_texture = std::make_shared<Rml::CallbackTexture>(GetRenderManager()->MakeCallbackTexture(
			[color](const Rml::CallbackTextureInterface& _interface)
			{
				constexpr auto width = g_tileSize * 3;
				std::vector<Rml::byte> buffer(static_cast<size_t>(width) * g_tileSize * 4);

				for (int y = 0; y < g_tileSize; ++y)
				{
					for (int x = 0; x < width; ++x)
					{
						const auto tile = x / g_tileSize;
						const auto extent = tile == 2 ? g_glowExtent : g_lensExtent;
						const auto texel = 2.0f * extent / static_cast<float>(g_tileSize);
						const auto px = (static_cast<float>(x % g_tileSize) + 0.5f) * texel - extent;
						const auto py = (static_cast<float>(y) + 0.5f) * texel - extent;

						Pixel pixel;
						if (tile == 2)
							pixel.blend(color, 0.5f * (1.0f - gradient(std::hypot(px, py), 0.6f, g_glowExtent)));
						else
							pixel = getLensPixel(px, py, texel, tile == 1, color);

						auto* dst = &buffer[(static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 4];
						dst[0] = static_cast<Rml::byte>(std::lround(pixel.color.r * 255.0f));
						dst[1] = static_cast<Rml::byte>(std::lround(pixel.color.g * 255.0f));
						dst[2] = static_cast<Rml::byte>(std::lround(pixel.color.b * 255.0f));
						dst[3] = static_cast<Rml::byte>(std::lround(pixel.alpha * 255.0f));
					}
				}
				return _interface.GenerateTexture(buffer, Rml::Vector2i(width, g_tileSize));
			}));
		shared = m_texture;
	}
}
